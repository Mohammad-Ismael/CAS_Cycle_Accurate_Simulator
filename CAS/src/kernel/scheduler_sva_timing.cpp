#include "scheduler_internal.hpp"

void StratifiedScheduler::capture_preponed_samples() {
    if (engine.clocking_blocks.empty() && engine.sva_assertions.empty()) {
        return;
    }
    if (preponed_net_values.size() != engine.netlist.size()) {
        preponed_net_values.resize(engine.netlist.size());
    }
    for (uint32_t nid : preponed_watched_nets) {
        if (nid < engine.netlist.size()) {
            preponed_net_values[nid] = engine.netlist[nid].value;
        }
    }
    if (!engine.clocking_blocks.empty()) {
        net_time_history[current_sim_time] = preponed_net_values;
        while (net_time_history.size() > 1024) {
            net_time_history.erase(net_time_history.begin());
        }
    }
}

LogicVal StratifiedScheduler::get_historical_net_value(size_t net_id, uint64_t sample_time) const {
    if (net_time_history.empty()) {
        return net_id < engine.netlist.size() ? engine.netlist[net_id].value : LogicVal::make_x(1);
    }
    auto it = net_time_history.upper_bound(sample_time);
    if (it != net_time_history.begin()) {
        --it;
        if (net_id < it->second.size()) {
            return it->second[net_id];
        }
    }
    return net_id < engine.netlist.size() ? engine.netlist[net_id].value : LogicVal::make_x(1);
}

bool StratifiedScheduler::evaluate_sva_assertions() {
    if (engine.sva_assertions.empty()) return false;
    if (!sva_rst_cache_ready) {
        sva_cached_rst_nid.assign(engine.sva_assertions.size(), (size_t)-1);
        sva_clock_nets.clear();
        for (size_t i = 0; i < engine.sva_assertions.size(); ++i) {
            const auto& a = engine.sva_assertions[i];
            size_t rn = engine.get_net_id(a.scope, "rst_ni");
            if (rn == (size_t)-1) rn = engine.get_net_id(a.scope, "rst_n");
            sva_cached_rst_nid[i] = rn;
            if (a.clock_net_id < engine.netlist.size()) {
                sva_clock_nets.push_back(static_cast<uint32_t>(a.clock_net_id));
            }
        }
        std::sort(sva_clock_nets.begin(), sva_clock_nets.end());
        sva_clock_nets.erase(std::unique(sva_clock_nets.begin(), sva_clock_nets.end()), sva_clock_nets.end());
        sva_rst_cache_ready = true;
    }
    bool any_clk_event = false;
    for (uint32_t cnid : sva_clock_nets) {
        const auto& cn = engine.netlist[cnid];
        if (cn.modified || cn.is_posedge() || cn.is_negedge()) {
            any_clk_event = true;
            break;
        }
    }
    if (!any_clk_event) return false;
    bool activity = false;

    auto is_known_true = [](const LogicVal& v) -> bool {
        if (v.is_real) return v.real_val != 0.0;
        if (v.is_string) return !v.str_val.empty();
        return !v.is_unknown() && v.is_true();
    };

    for (size_t asrt_idx = 0; asrt_idx < engine.sva_assertions.size(); ++asrt_idx) {
        auto& asrt = engine.sva_assertions[asrt_idx];
        if (asrt.fired_in_time_slot) continue;
        if (asrt.clock_net_id >= engine.netlist.size()) continue;

        const auto& clk_net = engine.netlist[asrt.clock_net_id];
        bool clk_triggered = false;
        if (asrt.clock_edge == EdgeType::POSEDGE && clk_net.is_posedge()) {
            clk_triggered = true;
        } else if (asrt.clock_edge == EdgeType::NEGEDGE && clk_net.is_negedge()) {
            clk_triggered = true;
        } else if (asrt.clock_edge == EdgeType::LEVEL && clk_net.modified) {
            clk_triggered = true;
        }

        if (!clk_triggered) continue;
        asrt.fired_in_time_slot = true;

        auto& ch = sva_clock_history[asrt.clock_net_id];
        if (sva_needs_clock_history && ch.last_recorded_time != current_sim_time) {
            ch.last_recorded_time = current_sim_time;
            ch.snapshots.push_back(preponed_net_values);
            if (ch.snapshots.size() > 256) {
                ch.snapshots.pop_front();
            }
        }

        // OBSERVED REGION: evaluate property against preponed samples
        std::vector<PendingSubroutineCall> pending_subroutines;
        engine.evaluator.get_expr_eval().set_pending_subroutines(&pending_subroutines);
        engine.evaluator.get_expr_eval().set_preponed_override(&preponed_net_values);
        engine.evaluator.get_expr_eval().set_current_clock_history(&ch.snapshots);

        // Check disable iff (using current net values per IEEE 1800)
        bool disabled = false;
        engine.evaluator.get_expr_eval().set_preponed_override(nullptr);
        if (asrt.disable_expr) {
            LogicVal dis_val = engine.evaluator.get_expr_eval().eval(asrt.disable_expr, asrt.scope);
            if (is_known_true(dis_val) || dis_val.is_unknown()) {
                disabled = true;
            }
        }
        if (!disabled) {
            size_t rst_nid = (asrt_idx < sva_cached_rst_nid.size()) ? sva_cached_rst_nid[asrt_idx] : (size_t)-1;
            if (rst_nid != (size_t)-1) {
                const auto& rst_val = engine.netlist[rst_nid].value;
                if (rst_val.is_unknown() || rst_val.aval == 0) {
                    disabled = true;
                }
            }
        }
        engine.evaluator.get_expr_eval().set_preponed_override(&preponed_net_values);

        if (disabled) {
            asrt.threads.clear();
            engine.evaluator.get_expr_eval().set_pending_subroutines(nullptr);
            engine.evaluator.get_expr_eval().set_current_clock_history(nullptr);
            engine.evaluator.get_expr_eval().set_preponed_override(nullptr);
            continue;
        }

        const auto& steps = asrt.consequent_steps;

        auto advance_thread = [&](SvaThread& th) {
            engine.evaluator.get_expr_eval().set_sva_local_vars(&th.local_vars);
            if (th.remaining_delay > 0) {
                th.remaining_delay--;
            }
            while (th.remaining_delay == 0 && th.state == SvaThreadState::PENDING_CONSEQUENT) {
                if (th.step_index >= steps.size()) {
                    th.state = SvaThreadState::MATCHED;
                    break;
                }
                const auto& step = steps[th.step_index];
                LogicVal val = engine.evaluator.get_expr_eval().eval(step.expr, asrt.scope);
                bool expr_true = is_known_true(val);

                if (step.rep_type == RepetitionType::CONSECUTIVE) {
                    if (expr_true) {
                        th.current_rep_count++;
                        if (th.current_rep_count >= step.max_count) {
                            th.step_index++;
                            if (th.step_index >= steps.size()) {
                                th.state = SvaThreadState::MATCHED;
                                break;
                            } else {
                                th.remaining_delay = steps[th.step_index].cycle_delay;
                                th.current_rep_count = 0;
                                th.target_rep_count = steps[th.step_index].max_count;
                                th.rep_type = steps[th.step_index].rep_type;
                                if (th.remaining_delay > 0) break;
                            }
                        } else {
                            break;
                        }
                    } else {
                        if (th.current_rep_count >= step.min_count) {
                            th.step_index++;
                            if (th.step_index >= steps.size()) {
                                th.state = SvaThreadState::MATCHED;
                                break;
                            } else {
                                th.remaining_delay = steps[th.step_index].cycle_delay;
                                th.current_rep_count = 0;
                                th.target_rep_count = steps[th.step_index].max_count;
                                th.rep_type = steps[th.step_index].rep_type;
                                if (th.remaining_delay > 0) break;
                            }
                        } else {
                            th.state = SvaThreadState::FAILED;
                            break;
                        }
                    }
                } else if (step.rep_type == RepetitionType::GOTO) {
                    if (expr_true) {
                        th.current_rep_count++;
                        if (th.current_rep_count >= step.max_count) {
                            th.step_index++;
                            if (th.step_index >= steps.size()) {
                                th.state = SvaThreadState::MATCHED;
                                break;
                            } else {
                                th.remaining_delay = steps[th.step_index].cycle_delay;
                                th.current_rep_count = 0;
                                th.target_rep_count = steps[th.step_index].max_count;
                                th.rep_type = steps[th.step_index].rep_type;
                                if (th.remaining_delay > 0) break;
                            }
                        } else {
                            break;
                        }
                    } else {
                        break;
                    }
                } else if (step.rep_type == RepetitionType::NON_CONSECUTIVE) {
                    if (expr_true) {
                        th.current_rep_count++;
                        if (th.current_rep_count >= step.max_count) {
                            th.step_index++;
                            if (th.step_index >= steps.size()) {
                                th.state = SvaThreadState::MATCHED;
                                break;
                            } else {
                                th.remaining_delay = steps[th.step_index].cycle_delay;
                                th.current_rep_count = 0;
                                th.target_rep_count = steps[th.step_index].max_count;
                                th.rep_type = steps[th.step_index].rep_type;
                                if (th.remaining_delay > 0) break;
                            }
                        } else {
                            break;
                        }
                    } else {
                        break;
                    }
                }
            }
            engine.evaluator.get_expr_eval().set_sva_local_vars(nullptr);
        };

        // 1. Advance existing pending threads
        for (auto& th : asrt.threads) {
            if (th.state == SvaThreadState::PENDING_CONSEQUENT) {
                advance_thread(th);
            }
        }

        // 2. Evaluate antecedent on this clock edge for new assertion attempt
        if (asrt.antecedent) {
            SvaThread new_th;
            new_th.state = SvaThreadState::PENDING_CONSEQUENT;
            new_th.step_index = 0;
            new_th.current_rep_count = 0;
            for (const auto& lv : asrt.local_vars) {
                new_th.local_vars[lv.name] = LogicVal(lv.width > 0 ? lv.width : 32, 0);
            }
            if (!steps.empty()) {
                new_th.target_rep_count = steps[0].max_count;
                new_th.rep_type = steps[0].rep_type;
            }

            engine.evaluator.get_expr_eval().set_sva_local_vars(&new_th.local_vars);
            LogicVal a_val = engine.evaluator.get_expr_eval().eval(asrt.antecedent, asrt.scope);
            engine.evaluator.get_expr_eval().set_sva_local_vars(nullptr);

            if (is_known_true(a_val)) {
                if (asrt.imp_type == ImplicationType::NON_OVERLAPPING) {
                    new_th.remaining_delay = 1 + ((!steps.empty()) ? steps[0].cycle_delay : 0);
                    asrt.threads.push_back(new_th);
                } else if (asrt.imp_type == ImplicationType::OVERLAPPING) {
                    new_th.remaining_delay = (!steps.empty()) ? steps[0].cycle_delay : 0;
                    if (new_th.remaining_delay == 0) {
                        advance_thread(new_th);
                    }
                    asrt.threads.push_back(new_th);
                } else {
                    new_th.remaining_delay = (!steps.empty()) ? steps[0].cycle_delay : 0;
                    if (new_th.remaining_delay == 0) {
                        advance_thread(new_th);
                    }
                    asrt.threads.push_back(new_th);
                }
            } else if (!asrt.consequent) {
                new_th.state = SvaThreadState::FAILED;
                asrt.threads.push_back(new_th);
            }
        }

        engine.evaluator.get_expr_eval().set_pending_subroutines(nullptr);
        engine.evaluator.get_expr_eval().set_current_clock_history(nullptr);
        engine.evaluator.get_expr_eval().set_preponed_override(nullptr);

        // REACTIVE REGION: execute pending sequence match subroutines (Â§16.11)
        for (const auto& sub : pending_subroutines) {
            engine.execute_sva_subroutine(sub.name, sub.args, sub.scope);
            activity = true;
        }

        // REACTIVE REGION: execute action blocks for completed threads
        BoundProcess action_bp;
        action_bp.scope = asrt.scope;

        std::vector<SvaThread> remaining_threads;
        for (const auto& th : asrt.threads) {
            if (th.state == SvaThreadState::MATCHED) {
                for (auto* stmt : asrt.pass_statements) {
                    engine.evaluator.execute_statement(stmt, action_bp);
                }
                activity = true;
            } else if (th.state == SvaThreadState::FAILED) {
                for (auto* stmt : asrt.fail_statements) {
                    engine.evaluator.execute_statement(stmt, action_bp);
                }
                activity = true;
            } else {
                remaining_threads.push_back(th);
            }
        }
        asrt.threads = std::move(remaining_threads);
    }

    return activity;
}

bool StratifiedScheduler::evaluate_timing_checks() {
    if (engine.timing_checks.empty()) return false;
    bool activity = false;
    for (auto& rtc : engine.timing_checks) {
        uint64_t u_fs = engine.get_scope_timeunit_fs(rtc.scope);
        uint64_t ratio = (engine.global_prec_fs > 0 && u_fs >= engine.global_prec_fs) ? (u_fs / engine.global_prec_fs) : 1;
        if (rtc.ref_net_id >= engine.netlist.size()) continue;
        const auto& ref_net = engine.netlist[rtc.ref_net_id];

        // Check if reference event occurred
        bool ref_edge_occurred = false;
        if (ref_net.change_counter != rtc.last_ref_change_counter) {
            rtc.last_ref_change_counter = ref_net.change_counter;
            if (rtc.ref_edge == TimingCheckEdge::POSEDGE && ref_net.is_posedge()) {
                ref_edge_occurred = true;
            } else if (rtc.ref_edge == TimingCheckEdge::NEGEDGE && ref_net.is_negedge()) {
                ref_edge_occurred = true;
            } else if (rtc.ref_edge == TimingCheckEdge::ANY && ref_net.modified) {
                ref_edge_occurred = true;
            }
        }

        // Check if data event occurred
        bool data_edge_occurred = false;
        if (rtc.data_net_id < engine.netlist.size()) {
            const auto& data_net = engine.netlist[rtc.data_net_id];
            if (data_net.change_counter != rtc.last_data_change_counter) {
                rtc.last_data_change_counter = data_net.change_counter;
                if (rtc.data_edge == TimingCheckEdge::POSEDGE && data_net.is_posedge()) {
                    data_edge_occurred = true;
                } else if (rtc.data_edge == TimingCheckEdge::NEGEDGE && data_net.is_negedge()) {
                    data_edge_occurred = true;
                } else if (rtc.data_edge == TimingCheckEdge::ANY && data_net.modified) {
                    data_edge_occurred = true;
                }
            }
        }

        auto trigger_notifier = [&]() {
            if (rtc.notifier_net_id < engine.netlist.size()) {
                LogicVal cur_val = engine.netlist[rtc.notifier_net_id].value;
                LogicVal toggled = cur_val.to_bool() ? LogicVal(1, 0) : LogicVal(1, 1);
                engine.netlist[rtc.notifier_net_id].set(toggled);
                if (rtc.notifier_net_id < engine.alias_members.size()) {
                    for (size_t other_id : engine.alias_members[rtc.notifier_net_id]) {
                        if (other_id != rtc.notifier_net_id && other_id < engine.netlist.size()) {
                            engine.netlist[other_id].set(toggled);
                        }
                    }
                }
                activity = true;
            }
        };

        std::string fname = rtc.file;
        auto p = fname.rfind('/');
        if (p != std::string::npos) fname = fname.substr(p + 1);
        auto p2 = fname.rfind('\\');
        if (p2 != std::string::npos) fname = fname.substr(p2 + 1);
        if (fname.empty()) fname = "design.sv";

        std::string ref_edge_str = (rtc.ref_edge == TimingCheckEdge::POSEDGE) ? "posedge " : (rtc.ref_edge == TimingCheckEdge::NEGEDGE ? "negedge " : "");
        std::string data_edge_str = (rtc.data_edge == TimingCheckEdge::POSEDGE) ? "posedge " : (rtc.data_edge == TimingCheckEdge::NEGEDGE ? "negedge " : "");

        if (rtc.type == TimingCheckType::SETUP) {
            if (data_edge_occurred) {
                rtc.t_last_data = current_sim_time;
            }
            if (ref_edge_occurred) {
                uint64_t t_ref = current_sim_time;
                if (rtc.t_last_data != (uint64_t)-1) {
                    uint64_t elapsed = t_ref - rtc.t_last_data;
                    if (elapsed < rtc.limit_ticks) {
                        std::cout << "\"" << fname << "\", " << rtc.line << ": Timing violation in " << rtc.scope << "\n";
                        std::cout << "    $setup( " << rtc.data_name << ":" << (rtc.t_last_data / ratio) << ", "
                                  << ref_edge_str << rtc.ref_name << ":" << (t_ref / ratio) << ", limit: " << (rtc.limit_ticks / ratio) << " );\n";
                        trigger_notifier();
                    }
                }
                rtc.t_last_ref = t_ref;
            }
        } else if (rtc.type == TimingCheckType::HOLD) {
            if (ref_edge_occurred) {
                rtc.t_last_ref = current_sim_time;
            }
            if (data_edge_occurred) {
                uint64_t t_data = current_sim_time;
                if (rtc.t_last_ref != (uint64_t)-1) {
                    uint64_t elapsed = t_data - rtc.t_last_ref;
                    if (elapsed < rtc.limit_ticks) {
                        std::cout << "\"" << fname << "\", " << rtc.line << ": Timing violation in " << rtc.scope << "\n";
                        std::cout << "    $hold( " << ref_edge_str << rtc.ref_name << ":" << (rtc.t_last_ref / ratio) << ", "
                                  << rtc.data_name << ":" << (t_data / ratio) << ", limit: " << (rtc.limit_ticks / ratio) << " );\n";
                        trigger_notifier();
                    }
                }
                rtc.t_last_data = t_data;
            }
        } else if (rtc.type == TimingCheckType::WIDTH) {
            if (ref_edge_occurred) {
                if (rtc.t_last_ref != (uint64_t)-1) {
                    uint64_t elapsed = current_sim_time - rtc.t_last_ref;
                    if (elapsed < rtc.limit_ticks && elapsed > rtc.threshold_ticks) {
                        std::cout << "\"" << fname << "\", " << rtc.line << ": Timing violation in " << rtc.scope << "\n";
                        std::cout << "    $width( " << ref_edge_str << rtc.ref_name << ":" << (current_sim_time / ratio) << ", limit: " << (rtc.limit_ticks / ratio) << " );\n";
                        trigger_notifier();
                    }
                }
                rtc.t_last_ref = current_sim_time;
            }
        } else if (rtc.type == TimingCheckType::RECOVERY) {
            if (ref_edge_occurred) {
                rtc.t_last_ref = current_sim_time;
            }
            if (data_edge_occurred) {
                uint64_t t_data = current_sim_time;
                if (rtc.t_last_ref != (uint64_t)-1) {
                    uint64_t elapsed = t_data - rtc.t_last_ref;
                    if (elapsed < rtc.limit_ticks) {
                        std::cout << "\"" << fname << "\", " << rtc.line << ": Timing violation in " << rtc.scope << "\n";
                        std::cout << "    $recovery( " << ref_edge_str << rtc.ref_name << ":" << (rtc.t_last_ref / ratio) << ", "
                                  << data_edge_str << rtc.data_name << ":" << (t_data / ratio) << ", limit: " << (rtc.limit_ticks / ratio) << " );\n";
                        trigger_notifier();
                    }
                }
                rtc.t_last_data = t_data;
            }
        }
    }
    return activity;
}

void StratifiedScheduler::evaluate_clocking_blocks() {
    if (engine.clocking_blocks.empty()) return;
    for (size_t cb_idx = 0; cb_idx < engine.clocking_blocks.size(); ++cb_idx) {
        auto& cb = engine.clocking_blocks[cb_idx];
        if (cb.fired_in_time_slot) continue;
        if (cb.clock_net_id >= engine.netlist.size()) continue;

        const auto& clk_net = engine.netlist[cb.clock_net_id];
        bool clk_triggered = false;
        if (cb.clock_edge == EdgeType::POSEDGE && clk_net.is_posedge()) {
            clk_triggered = true;
        } else if (cb.clock_edge == EdgeType::NEGEDGE && clk_net.is_negedge()) {
            clk_triggered = true;
        }

        if (clk_triggered) {
            cb.fired_in_time_slot = true;
            // Preponed / historical sampling of input signals
            for (auto& kv : cb.signals) {
                if (kv.second.direction == "input" || kv.second.direction == "inout") {
                    if (kv.second.net_id < engine.netlist.size()) {
                        if (kv.second.is_1step) {
                            if (kv.second.net_id < preponed_net_values.size()) {
                                kv.second.sampled_value = preponed_net_values[kv.second.net_id];
                            } else {
                                kv.second.sampled_value = engine.netlist[kv.second.net_id].value;
                            }
                        } else if (kv.second.skew_ticks > 0) {
                            uint64_t sample_time = current_sim_time >= kv.second.skew_ticks ? current_sim_time - kv.second.skew_ticks : 0;
                            kv.second.sampled_value = get_historical_net_value(kv.second.net_id, sample_time);
                        } else {
                            kv.second.sampled_value = engine.netlist[kv.second.net_id].value;
                        }
                    }
                }
            }

            // Commit pending drives synchronized to this clock edge
            for (const auto& drv : cb.pending_drives) {
                uint64_t wake_time = current_sim_time + drv.skew_ticks;
                if (drv.skew_ticks == 0) {
                    queue_nba(drv.net_id, drv.val);
                } else {
                    queue_delayed_nba(wake_time, drv.net_id, drv.val);
                }
            }
            cb.pending_drives.clear();

            // Decrement cycle delays and wake up processes
            std::vector<size_t> pids_to_wake;
            for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
                auto& bp = engine.processes[pid];
                if (bp.is_waiting_cycle && bp.clocking_block_id == cb_idx) {
                    if (bp.cycle_delay_count > 0) {
                        bp.cycle_delay_count--;
                    }
                    if (bp.cycle_delay_count == 0) {
                        bp.is_waiting_cycle = false;
                        pids_to_wake.push_back(pid);
                    }
                }
            }
            for (size_t pid : pids_to_wake) {
                step_process(pid);
            }
        }
    }
}

void StratifiedScheduler::evaluate_covergroup_events() {
    if (engine.event_triggered_covergroups.empty()) return;
    for (uint64_t hid : engine.event_triggered_covergroups) {
        auto inst = engine.get_covergroup_instance(hid);
        if (!inst || inst->fired_in_time_slot) continue;
        if (inst->clock_net_id >= engine.netlist.size()) continue;

        const auto& clk_net = engine.netlist[inst->clock_net_id];
        bool clk_triggered = false;
        if (inst->clock_edge == EdgeType::POSEDGE && clk_net.is_posedge()) {
            clk_triggered = true;
        } else if (inst->clock_edge == EdgeType::NEGEDGE && clk_net.is_negedge()) {
            clk_triggered = true;
        } else if (inst->clock_edge == EdgeType::LEVEL && clk_net.modified) {
            clk_triggered = true;
        }

        if (clk_triggered) {
            inst->fired_in_time_slot = true;
            inst->sample([&](ExpressionNode* e, const std::string& sc) {
                return engine.evaluator.eval_expr(e, sc.empty() ? inst->creation_scope : sc);
            });
        }
    }
}

