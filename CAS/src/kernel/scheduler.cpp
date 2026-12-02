#include "scheduler_internal.hpp"

StratifiedScheduler::StratifiedScheduler(Engine& eng) : engine(eng) {}

void StratifiedScheduler::execute_final_processes() {
    if (final_processes_executed) return;
    final_processes_executed = true;
    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        auto& bp = engine.processes[pid];
        if (bp.proc && (bp.proc->type == ProcessType::FINAL || bp.proc->is_final)) {
            bp.completed = false;
            bp.pc = 0;
            step_process(pid);
        }
    }
}

void StratifiedScheduler::terminate() {
    execute_final_processes();
    simulation_active = false;
    time_wheel.clear();
}

static double t_slice_ms = 0;
static double t_rca_ms = 0;
static double t_proc_ms = 0;

void StratifiedScheduler::sync_all_native_nets() {
    native_nets_u64.resize(engine.netlist.size(), 0);
    native_nets_next.resize(engine.netlist.size(), 0);
    native_modified_mask.assign(engine.netlist.size(), 0);
    dirty_native_nets.clear();
    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        native_nets_u64[i] = engine.netlist[i].value.aval;
        native_nets_next[i] = engine.netlist[i].value.aval;
    }

    native_clk_net_ids.clear();
    for (auto& bp : engine.processes) {
        if (bp.is_native_seq && bp.proc) {
            for (auto& sens : bp.proc->sensitivity_list) {
                if (sens.edge == EdgeType::POSEDGE) {
                    if (sens.net_id == (size_t)-1) {
                        sens.net_id = engine.get_net_id(bp.scope, sens.signal_name);
                    }
                    if (sens.net_id < engine.netlist.size()) {
                        uint32_t cid = (sens.net_id < engine.canonical_net_map.size()) ?
                                       (uint32_t)engine.canonical_net_map[sens.net_id] : (uint32_t)sens.net_id;
                        bool exists = false;
                        for (uint32_t existing : native_clk_net_ids) {
                            if (existing == cid) { exists = true; break; }
                        }
                        if (!exists) {
                            native_clk_net_ids.push_back(cid);
                        }
                        if (sens.net_id != cid) {
                            exists = false;
                            for (uint32_t existing : native_clk_net_ids) {
                                if (existing == (uint32_t)sens.net_id) { exists = true; break; }
                            }
                            if (!exists) {
                                native_clk_net_ids.push_back((uint32_t)sens.net_id);
                            }
                        }
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        const auto& nname = engine.netlist[i].name;
        if (nname == "clk_i" || nname == "clk" || nname == "clk_sys" || nname == "IO_CLK") {
            uint32_t cid = (i < engine.canonical_net_map.size()) ?
                           (uint32_t)engine.canonical_net_map[i] : (uint32_t)i;
            bool exists = false;
            for (uint32_t existing : native_clk_net_ids) {
                if (existing == cid) { exists = true; break; }
            }
            if (!exists) {
                native_clk_net_ids.push_back(cid);
            }
        }
    }

    // Populate topological RCA lookup and target records
    is_topological_rca.assign(engine.resolved_continuous_assigns.size(), 0);
    topological_target_records.clear();
    for (uint32_t rca_idx : engine.get_topological_order().topological_rca_order) {
        if (rca_idx < engine.resolved_continuous_assigns.size()) {
            is_topological_rca[rca_idx] = 1;
            uint32_t nid = engine.resolved_continuous_assigns[rca_idx].target.net_id;
            if (nid < engine.netlist.size()) {
                uint32_t cid = (nid < engine.canonical_net_map.size()) ?
                               (uint32_t)engine.canonical_net_map[nid] : nid;
                topological_target_records.push_back({nid, cid, engine.netlist[nid].width, engine.netlist[nid].is_signed});
            }
        }
    }
    std::sort(topological_target_records.begin(), topological_target_records.end(),
        [](const TopoTargetRecord& a, const TopoTargetRecord& b) { return a.net_id < b.net_id; });
    topological_target_records.erase(
        std::unique(topological_target_records.begin(), topological_target_records.end(),
            [](const TopoTargetRecord& a, const TopoTargetRecord& b) { return a.net_id == b.net_id; }),
        topological_target_records.end());
}

void StratifiedScheduler::init_scheduler() {
    sync_all_native_nets();
    native_seq_dst_nets.clear();
    for (const auto& bp : engine.processes) {
        if (bp.is_native_seq) {
            for (uint32_t tid : bp.comb_target_nets) {
                native_seq_dst_nets.push_back(tid);
            }
        }
    }
    net_to_slice_bindings.assign(engine.netlist.size(), {});
    net_has_rca_driver.assign(engine.netlist.size(), 0);
    for (const auto& rca : engine.resolved_continuous_assigns) {
        if (rca.target.net_id < net_has_rca_driver.size()) {
            net_has_rca_driver[rca.target.net_id] = 1;
            size_t c = engine.get_canonical_net_id(rca.target.net_id);
            if (c < net_has_rca_driver.size()) net_has_rca_driver[c] = 1;
        }
    }
    net_slice_drive_count.assign(engine.netlist.size(), 0);
    for (const auto& b : engine.slice_bindings) {
        if (b.dst.net_id < net_slice_drive_count.size()) {
            net_slice_drive_count[b.dst.net_id]++;
            size_t c = engine.get_canonical_net_id(b.dst.net_id);
            if (c != b.dst.net_id && c < net_slice_drive_count.size()) net_slice_drive_count[c]++;
        }
    }
    for (size_t s_idx = 0; s_idx < engine.slice_bindings.size(); ++s_idx) {
        const auto& bind = engine.slice_bindings[s_idx];
        if (bind.src.net_id < engine.netlist.size()) {
            size_t canon_src = engine.get_canonical_net_id(bind.src.net_id);
            net_to_slice_bindings[canon_src].push_back((uint32_t)s_idx);
            if (bind.src.net_id != canon_src) {
                net_to_slice_bindings[bind.src.net_id].push_back((uint32_t)s_idx);
            }
        }
    }
    compute_comb_levels();
    slice_binding_enqueued.assign(engine.slice_bindings.size(), 0);
    dirty_slice_bindings.clear();
    for (uint32_t i = 0; i < engine.slice_bindings.size(); ++i) {
        enqueue_slice_binding(i);
    }
    mca_enqueued.assign(engine.memory_continuous_assigns.size(), 0);
    dirty_mcas.clear();
    for (uint32_t i = 0; i < engine.memory_continuous_assigns.size(); ++i) {
        enqueue_mca(i);
    }
    memory_fastpath.init(engine);
    has_sequential_processes = false;
    sequential_processes_info.clear();
    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        auto& bp = engine.processes[pid];
        if (bp.proc && bp.proc->type == ProcessType::SEQUENTIAL) {
            has_sequential_processes = true;
            SequentialProcessInfo spi;
            spi.pid = (uint32_t)pid;
            for (auto& sens : bp.proc->sensitivity_list) {
                if (sens.net_id == (size_t)-1) {
                    sens.net_id = engine.get_net_id(bp.scope, sens.signal_name);
                }
                size_t nid = sens.net_id;
                size_t cid = (nid != (size_t)-1) ? engine.get_canonical_net_id(nid) : (size_t)-1;
                spi.sensitivities.push_back({nid, cid, sens.edge});
            }
            sequential_processes_info.push_back(std::move(spi));
        }
    }

    // Precompute only the nets actually referenced by clocking blocks / SVA assertions
    preponed_watched_nets.clear();
    sva_needs_clock_history = false;
    if (!engine.clocking_blocks.empty() || !engine.sva_assertions.empty()) {
        std::vector<uint32_t> raw_nets;
        bool dummy_mem = false;
        std::function<bool(const ExpressionNode*)> uses_sampled = [&](const ExpressionNode* e) -> bool {
            if (!e) return false;
            if (dynamic_cast<const SysSampledFuncNode*>(e)) return true;
            if (auto u = dynamic_cast<const UnaryOpNode*>(e)) return uses_sampled(u->operand.get());
            if (auto b = dynamic_cast<const BinaryOpNode*>(e)) return uses_sampled(b->lhs.get()) || uses_sampled(b->rhs.get());
            if (auto t = dynamic_cast<const TernaryOpNode*>(e)) return uses_sampled(t->condition.get()) || uses_sampled(t->true_expr.get()) || uses_sampled(t->false_expr.get());
            if (auto c = dynamic_cast<const ConcatNode*>(e)) {
                for (const auto& el : c->elements) if (uses_sampled(el.get())) return true;
            }
            if (auto f = dynamic_cast<const FunctionCallNode*>(e)) {
                for (const auto& a : f->args) if (uses_sampled(a.get())) return true;
            }
            if (auto m = dynamic_cast<const MethodCallNode*>(e)) {
                if (uses_sampled(m->target_expr.get())) return true;
                for (const auto& a : m->args) if (uses_sampled(a.get())) return true;
            }
            if (auto sc = dynamic_cast<const SequenceConcatNode*>(e)) {
                for (const auto& el : sc->elements) if (uses_sampled(el.expr.get())) return true;
            }
            if (auto sm = dynamic_cast<const SequenceMatchItemNode*>(e)) {
                if (uses_sampled(sm->expr.get())) return true;
                for (const auto& ma : sm->match_assignments) if (uses_sampled(ma.expr.get())) return true;
            }
            return false;
        };
        for (const auto& cb : engine.clocking_blocks) {
            if (cb.clock_net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)cb.clock_net_id);
            for (const auto& kv : cb.signals) {
                if (kv.second.net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)kv.second.net_id);
            }
        }
        for (const auto& asrt : engine.sva_assertions) {
            if (asrt.clock_net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)asrt.clock_net_id);
            if (asrt.disable_expr) {
                collect_read_nets(asrt.disable_expr, asrt.scope, engine, raw_nets, dummy_mem);
                if (uses_sampled(asrt.disable_expr)) sva_needs_clock_history = true;
            }
            if (asrt.antecedent) {
                collect_read_nets(asrt.antecedent, asrt.scope, engine, raw_nets, dummy_mem);
                if (uses_sampled(asrt.antecedent)) sva_needs_clock_history = true;
            }
            for (const auto& st : asrt.consequent_steps) {
                if (st.expr) {
                    collect_read_nets(st.expr, asrt.scope, engine, raw_nets, dummy_mem);
                    if (uses_sampled(st.expr)) sva_needs_clock_history = true;
                }
            }
            size_t rst_nid = engine.get_net_id(asrt.scope, "rst_ni");
            if (rst_nid == (size_t)-1) rst_nid = engine.get_net_id(asrt.scope, "rst_n");
            if (rst_nid != (size_t)-1 && rst_nid < engine.netlist.size()) raw_nets.push_back((uint32_t)rst_nid);
        }
        for (uint32_t nid : raw_nets) {
            if (nid >= engine.netlist.size()) continue;
            preponed_watched_nets.push_back(nid);
            uint32_t cid = (uint32_t)engine.get_canonical_net_id(nid);
            if (cid < engine.netlist.size()) preponed_watched_nets.push_back(cid);
            if (cid < engine.alias_members.size()) {
                for (size_t aid : engine.alias_members[cid]) {
                    if (aid < engine.netlist.size()) preponed_watched_nets.push_back((uint32_t)aid);
                }
            }
        }
        std::sort(preponed_watched_nets.begin(), preponed_watched_nets.end());
        preponed_watched_nets.erase(std::unique(preponed_watched_nets.begin(), preponed_watched_nets.end()), preponed_watched_nets.end());
        preponed_net_values.assign(engine.netlist.size(), LogicVal());
    }
}

bool StratifiedScheduler::evaluate_sequential_blocks(uint32_t triggered_net_id, EdgeType edge) {
    auto seq_fn = (llvm_dispatch.is_active && llvm_dispatch.seq_clock_fn != nullptr)
                  ? llvm_dispatch.seq_clock_fn
                  : (native_dispatch.is_active ? native_dispatch.seq_clock_fn : nullptr);
    if (!has_sequential_processes && seq_fn == nullptr) return false;
    bool any_triggered = false;
    if (!native_seq_fired_in_time_slot && seq_fn != nullptr) {
        bool clock_triggered = false;
        if (triggered_net_id != UINT32_MAX) {
            if (edge == EdgeType::POSEDGE) {
                size_t canon_trig = (triggered_net_id < engine.canonical_net_map.size()) ?
                                     engine.canonical_net_map[triggered_net_id] : triggered_net_id;
                for (uint32_t cid : native_clk_net_ids) {
                    if (cid == triggered_net_id || cid == canon_trig) {
                        clock_triggered = true;
                        break;
                    }
                }
                if (!clock_triggered && triggered_net_id < engine.netlist.size()) {
                    const auto& nname = engine.netlist[triggered_net_id].name;
                    if (nname == "clk_i" || nname == "clk" || nname == "clk_sys" || nname == "IO_CLK") {
                        clock_triggered = true;
                    }
                }
            }
        } else {
            for (uint32_t cid : native_clk_net_ids) {
                if (cid < engine.netlist.size() && engine.netlist[cid].is_posedge()) {
                    clock_triggered = true;
                    break;
                }
            }
        }

        if (clock_triggered) {
            any_triggered = true;
            native_seq_fired_in_time_slot = true;
            if (native_nets_next.size() < native_nets_u64.size()) {
                native_nets_next.resize(native_nets_u64.size(), 0);
            }
            std::copy(native_nets_u64.begin(), native_nets_u64.end(), native_nets_next.begin());

            if (native_modified_mask.size() < native_nets_u64.size()) {
                native_modified_mask.assign(native_nets_u64.size(), 0);
            }

            auto whole_fn = (native_dispatch.is_active && native_dispatch.whole_cycle_fn != nullptr)
                            ? native_dispatch.whole_cycle_fn
                            : nullptr;

            if (whole_fn != nullptr) {
                // Fused monolithic execution: posedge flops + bulk commit + topological comb!
                whole_fn(
                    native_nets_u64.data(),
                    native_nets_next.data(),
                    native_modified_mask.data()
                );
            } else {
                seq_fn(
                    native_nets_u64.data(),
                    native_nets_next.data(),
                    native_modified_mask.data()
                );
            }

            dirty_native_nets.clear();
            cas::simd::simd_extract_dirty_indices(
                native_modified_mask.data(),
                native_modified_mask.size(),
                dirty_native_nets
            );
            for (uint32_t dst : native_seq_dst_nets) {
                if (dst < engine.netlist.size() && engine.netlist[dst].value.bval != 0) {
                    if (dst < native_modified_mask.size() && !native_modified_mask[dst]) {
                        native_modified_mask[dst] = 1;
                        dirty_native_nets.push_back(dst);
                    }
                }
            }

            if (memory_fastpath.bus.is_valid) {
                memory_fastpath.service_memory_cycle(
                    engine,
                    native_nets_u64.data(),
                    native_nets_next.data(),
                    native_modified_mask.data(),
                    dirty_native_nets
                );
            }

            if (whole_fn != nullptr) {
                // Commit native clock updates to engine.netlist immediately
                commit_native_clock_updates();

                if (memory_fastpath.bus.is_valid) {
                    auto topo_fn = (llvm_dispatch.is_active && llvm_dispatch.topological_comb_fn != nullptr)
                                   ? llvm_dispatch.topological_comb_fn
                                   : (native_dispatch.is_active ? native_dispatch.topological_comb_fn : nullptr);
                    if (topo_fn != nullptr) {
                        topo_fn(native_nets_u64.data());
                    }
                }

                // Sync topological target nets to engine.netlist
                for (const auto& rec : topological_target_records) {
                    uint64_t val = native_nets_u64[rec.net_id];
                    if (val != engine.netlist[rec.net_id].value.aval || engine.netlist[rec.net_id].value.bval != 0) {
                        LogicVal lval = LogicVal::from_u64_2state(val, rec.width, rec.is_signed);
                        engine.netlist[rec.net_id].set(lval);
                        if (rec.net_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[rec.net_id]) {
                                if (other_id != rec.net_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(lval);
                                    native_nets_u64[other_id] = val;
                                }
                            }
                        }
                        notify_net_changed(rec.canon_id);
                    }
                }
                comb_dirty = false;
            } else {
                comb_dirty = true;
            }
            for (auto& bp : engine.processes) {
                if (bp.is_native_seq) {
                    bp.fired_in_time_slot = true;
                }
            }
        }
    }

    for (const auto& spi : sequential_processes_info) {
        auto& bp = engine.processes[spi.pid];
        if (bp.fired_in_time_slot) continue;
        if (seq_fn != nullptr && bp.is_native_seq) continue;

        bool triggered = false;
        for (const auto& sens : spi.sensitivities) {
            size_t net_id = sens.net_id;
            if (net_id == (size_t)-1) continue;
            const auto& net = engine.netlist[net_id];
            size_t canon_id = sens.canon_id;
            const auto& canon_net = (canon_id < engine.netlist.size()) ? engine.netlist[canon_id] : net;

            bool is_active_low_rst_at_t0 = (current_sim_time == 0 && 
                                            spi.sensitivities.size() > 1 && 
                                            sens.edge == EdgeType::NEGEDGE && 
                                            ((net.value.bval == 0 && (net.value.aval & 1) == 0) || 
                                             (canon_net.value.bval == 0 && (canon_net.value.aval & 1) == 0)));

            if (sens.edge == EdgeType::POSEDGE && (net.is_posedge() || canon_net.is_posedge())) { triggered = true; break; }
            else if (sens.edge == EdgeType::NEGEDGE && (net.is_negedge() || canon_net.is_negedge() || is_active_low_rst_at_t0)) { triggered = true; break; }
            else if (sens.edge == EdgeType::LEVEL && (net.modified || canon_net.modified || net.changed_in_current_sim_time || net.value != net.prev_value)) { triggered = true; break; }
        }

        if (triggered) {
            any_triggered = true;
            comb_dirty = true;
            bp.fired_in_time_slot = true;
            bool has_delay = false;
            for (auto& s : bp.proc->body) {
                if (dynamic_cast<DelayStatementNode*>(s.get())) {
                    has_delay = true;
                    break;
                }
            }
            if (has_delay) {
                bp.completed = false;
                bp.pc = 0;
                step_process(bp.pid);
            } else if (bp.is_pure_fast_proc) {
                engine.evaluator.execute_fast_assignments(bp);
            } else {
                ProcessContextGuard ctx_guard(engine, bp.pid);
                for (auto& stmt : bp.proc->body) {
                    engine.evaluator.execute_statement(stmt.get(), bp);
                }
            }
        }
    }
    return any_triggered;
}

bool StratifiedScheduler::commit_native_clock_updates() {
    if (dirty_native_nets.empty()) return false;

    comb_dirty = true;
    nba_commits_count++;

    for (uint32_t dst : dirty_native_nets) {
        if (dst >= engine.netlist.size()) continue;
        native_modified_mask[dst] = 0;

        uint64_t new_val = native_nets_next[dst];
        native_nets_u64[dst] = new_val;

        size_t target_id = (dst < engine.canonical_net_map.size()) ? engine.canonical_net_map[dst] : dst;
        if (!engine.netlist[target_id].has_procedural_assign) {
            LogicVal lval = LogicVal::from_u64_2state(
                new_val, engine.netlist[target_id].width, engine.netlist[target_id].is_signed);
            engine.netlist[target_id].set(lval);
            if (dst != target_id) {
                engine.netlist[dst].set(lval);
                if (dst < native_nets_u64.size()) {
                    native_nets_u64[dst] = new_val;
                }
            }

            if (target_id < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[target_id]) {
                    if (other_id != target_id && other_id < engine.netlist.size()) {
                        engine.netlist[other_id].set(lval);
                        if (other_id < native_nets_u64.size()) {
                            native_nets_u64[other_id] = new_val;
                        }
                    }
                }
            }
            notify_net_changed(target_id);
        }
    }
    dirty_native_nets.clear();
    return true;
}

bool StratifiedScheduler::commit_nba_updates() {
    bool native_committed = commit_native_clock_updates();

    if (!native_committed && nba_queue.empty() && nba_mem_queue.empty() && nba_event_queue.empty()) return false;
    comb_dirty = true;

    if (!nba_queue.empty()) {
        nba_commits_count++;
        for (const auto& update : nba_queue) {
            size_t target_id = (update.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[update.net_id] : update.net_id;
            if (!engine.netlist[target_id].has_procedural_assign) {
                LogicVal old_val = engine.netlist[target_id].value;
                if (update.is_slice) {
                    auto& net = engine.netlist[target_id];
                    LogicVal new_val = net.value;
                    new_val.deposit_slice(update.offset, update.slice_width, update.val);
                    net.set(new_val);
                    if (target_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[target_id]) {
                            if (other_id != target_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(new_val);
                            }
                        }
                    }
                } else {
                    engine.netlist[target_id].set(update.val);
                    if (target_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[target_id]) {
                            if (other_id != target_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(update.val);
                            }
                        }
                    }
                }
                if (engine.netlist[target_id].value != old_val) {
                    notify_net_changed(target_id);
                }
            }
        }
        nba_queue.clear();
    }

    for (const auto& mem_up : nba_mem_queue) {
        if (engine.memory_map.find(mem_up.mem_scoped_name) != engine.memory_map.end()) {
            auto& mem = engine.memory_map.at(mem_up.mem_scoped_name);
            LogicVal old_v = mem.get_raw_word(mem_up.addr);
            if (mem_up.is_slice) {
                LogicVal cur = old_v;
                cur.deposit_slice(mem_up.offset, mem_up.slice_width, mem_up.val);
                mem.set_raw_word(mem_up.addr, cur);
            } else {
                mem.set_raw_word(mem_up.addr, mem_up.val);
            }
            if (mem.get_raw_word(mem_up.addr) != old_v) {
                notify_mem_changed(mem_up.mem_scoped_name);
            }
        }
    }
    nba_mem_queue.clear();

    if (!nba_event_queue.empty()) {
        std::vector<NBAEventItem> current_events = std::move(nba_event_queue);
        nba_event_queue.clear();
        for (const auto& ev_item : current_events) {
            trigger_named_event_id(ev_item.event_id);
        }
    }

    return true;
}

bool StratifiedScheduler::resume_waiting_processes(bool for_reactive) {
    bool resumed_any = false;

    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        auto& bp = engine.processes[pid];
        if (!bp.wait_target.active) continue;
        if (bp.is_reactive != for_reactive) continue;

        if (bp.wait_target.target_local) {
            if (bp.wait_target.target_local->change_counter > bp.wait_target.initial_local_cc) {
                bp.wait_target.active = false;
                bp.wait_target.target_local = nullptr;
                step_process(pid);
                resumed_any = true;
            }
            continue;
        }

        const auto& net = engine.netlist[bp.wait_target.net_id];
        size_t canon_id = engine.get_canonical_net_id(bp.wait_target.net_id);
        const auto& canon_net = engine.netlist[canon_id];
        uint64_t current_cc = std::max(net.change_counter, canon_net.change_counter);
        if (current_cc <= bp.wait_target.initial_change_counter) continue;

        bool event_matched = false;

        if (bp.wait_target.edge == EdgeType::POSEDGE && (net.is_posedge() || canon_net.is_posedge())) {
            event_matched = true;
        } else if (bp.wait_target.edge == EdgeType::NEGEDGE && (net.is_negedge() || canon_net.is_negedge())) {
            event_matched = true;
        } else if (bp.wait_target.edge == EdgeType::LEVEL) {
            event_matched = true;
        }

        if (event_matched) {
            bp.wait_target.active = false;
            step_process(pid);
            resumed_any = true;
        }
    }

    return resumed_any;
}

void StratifiedScheduler::check_program_completion() {
    bool has_program = false;
    bool all_completed = true;

    for (const auto& bp : engine.processes) {
        if (bp.is_program_process) {
            has_program = true;
            if (!bp.completed) {
                all_completed = false;
                break;
            }
        }
    }

    if (has_program && all_completed) {
        terminate();
    }
}

static bool stmt_has_timing_control(const StatementNode* stmt) {
    if (!stmt) return false;
    if (dynamic_cast<const EventControlStatementNode*>(stmt)) return true;
    if (dynamic_cast<const DelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const CycleDelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitEventTriggeredStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitConditionStatementNode*>(stmt)) return true;
    if (auto blk = dynamic_cast<const BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) {
            if (stmt_has_timing_control(s.get())) return true;
        }
    }
    if (auto if_s = dynamic_cast<const IfStatementNode*>(stmt)) {
        for (const auto& s : if_s->then_branch) {
            if (stmt_has_timing_control(s.get())) return true;
        }
        for (const auto& s : if_s->else_branch) {
            if (stmt_has_timing_control(s.get())) return true;
        }
    }
    if (auto for_s = dynamic_cast<const ForStatementNode*>(stmt)) {
        if (stmt_has_timing_control(for_s->init_stmt.get())) return true;
        if (stmt_has_timing_control(for_s->step_stmt.get())) return true;
        for (const auto& s : for_s->body) {
            if (stmt_has_timing_control(s.get())) return true;
        }
    }
    if (auto wh_s = dynamic_cast<const WhileStatementNode*>(stmt)) {
        for (const auto& s : wh_s->body) {
            if (stmt_has_timing_control(s.get())) return true;
        }
    }
    if (auto rep_s = dynamic_cast<const RepeatStatementNode*>(stmt)) {
        for (const auto& s : rep_s->body) {
            if (stmt_has_timing_control(s.get())) return true;
        }
    }
    return false;
}

void StratifiedScheduler::step_process(size_t pid) {
    if (!simulation_active) return;
    if (pid >= engine.processes.size()) return;
    auto& initial_bp = engine.processes[pid];
    if (initial_bp.completed || initial_bp.wait_target.active || initial_bp.fork_barrier.active || initial_bp.is_delayed || initial_bp.is_waiting_fork || initial_bp.waiting_event_id != (size_t)-1 || initial_bp.is_waiting_cycle || initial_bp.is_waiting_sync) return;

    engine.evaluator.set_current_process(&initial_bp);
    ProcessContextGuard ctx_guard(engine, pid);

    size_t step_guard = 0;
    while (simulation_active) {
        if (++step_guard > 500000) {
            std::cerr << "\n[CAS-FATAL-LOOP] Infinite loop detected in step_process for pid=" << pid 
                      << " scope=" << initial_bp.scope << " pc=" << initial_bp.pc 
                      << " at T=" << current_sim_time << " ns! Breaking loop.\n";
            initial_bp.completed = true;
            break;
        }
        if (pid >= engine.processes.size()) break;
        auto& bp = engine.processes[pid];
        if (bp.completed || bp.wait_target.active || bp.fork_barrier.active || bp.is_delayed || bp.is_waiting_fork || bp.waiting_event_id != (size_t)-1 || bp.is_waiting_cycle || bp.is_waiting_sync) break;
        engine.evaluator.set_current_process(&bp);

        // A. Execution within an active task activation frame
        if (!bp.call_stack.empty() && (bp.parent_pid == (size_t)-1 || bp.dynamic_statements.empty() || bp.call_stack.size() > bp.base_call_stack_depth)) {
            auto& cur_frame = bp.call_stack.back();
            if (cur_frame.this_obj) {
                engine.evaluator.set_current_this(cur_frame.this_obj);
            }
            if (cur_frame.is_looping && !cur_frame.returned && cur_frame.pc >= cur_frame.flattened_body.size()) {
                cur_frame.pc = cur_frame.loop_start_pc;
            }
            if (cur_frame.pc >= cur_frame.flattened_body.size() || cur_frame.returned) {
                // Task body finished: write back output bindings and pop frame
                for (const auto& binding : cur_frame.output_bindings) {
                    LocalVar* lv = cur_frame.local_frame.get_var(binding.first);
                    if (lv) {
                        write_task_output(bp, binding.second, lv->value);
                    }
                }
                if (cur_frame.task_node && !cur_frame.task_node->is_automatic) {
                    engine.static_task_frames[cur_frame.task_node] = cur_frame.local_frame;
                }
                bp.call_stack.pop_back();
                ClassObject* next_this = nullptr;
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (it->this_obj) {
                        next_this = it->this_obj;
                        break;
                    }
                }
                engine.evaluator.set_current_this(next_this);
                if (bp.call_stack.empty()) {
                    bp.pc++;
                } else {
                    bp.call_stack.back().pc++;
                }
                continue;
            }

            StatementNode* stmt = cur_frame.flattened_body[cur_frame.pc];

            // Cycle Delay inside task: ##N
            if (auto cdelay = dynamic_cast<CycleDelayStatementNode*>(stmt)) {
                cur_frame.pc++;
                int64_t cycles = 1;
                if (cdelay->cycle_expr) {
                    LogicVal cval = engine.evaluator.eval_expr(cdelay->cycle_expr.get(), bp.scope);
                    cycles = cval.is_unknown() ? 0 : (int64_t)cval.aval;
                }
                if (cycles > 0) {
                    size_t cb_id = engine.get_clocking_block_id(cdelay->clocking_name, bp.scope);
                    if (cb_id == (size_t)-1) {
                        throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                    }
                    bp.is_waiting_cycle = true;
                    bp.cycle_delay_count = (size_t)cycles;
                    bp.clocking_block_id = cb_id;
                    break;
                }
                continue;
            }

            // Procedural Delay inside task: #delay
            if (auto delay = dynamic_cast<DelayStatementNode*>(stmt)) {
                cur_frame.pc++;
                uint64_t d = delay->delay;
                if (delay->is_time_literal) {
                    double d_ticks = delay->time_fs / (double)engine.global_prec_fs;
                    d = (uint64_t)std::round(d_ticks);
                } else if (delay->delay_expr) {
                    LogicVal dval = engine.evaluator.eval_expr(delay->delay_expr.get(), bp.scope);
                    double raw_d = dval.is_unknown() ? 0.0 : dval.to_real();
                    d = (uint64_t)std::round(raw_d * bp.cached_delay_scale);
                } else if (delay->raw_delay >= 0.0 && engine.global_prec_fs > 0) {
                    d = (uint64_t)std::round(delay->raw_delay * bp.cached_delay_scale);
                }
                uint64_t wake_time = current_sim_time + d;
                bp.is_delayed = true;
                time_wheel.schedule(wake_time, (uint32_t)pid);
                break;
            }

            // Procedural Event Control inside task: @(...)
            if (auto ev_stmt = dynamic_cast<EventControlStatementNode*>(stmt)) {
                std::string resolved_sig = ev_stmt->signal_name;
                for (const auto& idx : ev_stmt->index_exprs) {
                    if (idx) {
                        auto val = engine.evaluator.get_expr_eval().eval(idx.get(), bp.scope);
                        if (val.is_string) {
                            resolved_sig += "[" + val.str_val + "]";
                        } else {
                            resolved_sig += "[" + std::to_string(val.aval) + "]";
                        }
                    }
                }
                std::string scoped_sig = bp.scope.empty() ? resolved_sig : (bp.scope + "." + resolved_sig);
                size_t ev_id = (size_t)-1;
                if (engine.named_event_map.find(scoped_sig) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(scoped_sig);
                } else if (engine.named_event_map.find(resolved_sig) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(resolved_sig);
                } else if (!ev_stmt->index_exprs.empty() || resolved_sig.find('[') != std::string::npos) {
                    std::string base = ev_stmt->signal_name;
                    std::string scoped_base = bp.scope.empty() ? base : (bp.scope + "." + base);
                    if (engine.named_event_map.count(scoped_base) || engine.named_event_map.count(base)) {
                        ev_id = engine.named_events.size();
                        engine.named_events.push_back({scoped_sig, (uint64_t)-1, {}});
                        engine.named_event_map[scoped_sig] = ev_id;
                        if (engine.named_event_map.find(resolved_sig) == engine.named_event_map.end()) {
                            engine.named_event_map[resolved_sig] = ev_id;
                        }
                    }
                }
                if (ev_id != (size_t)-1) {
                    cur_frame.pc++;
                    bp.waiting_event_id = ev_id;
                    engine.named_events[ev_id].waiting_pids.push_back(pid);
                    break;
                }

                LocalVar* local = nullptr;
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    local = it->local_frame.get_var(resolved_sig);
                    if (local) break;
                }
                if (local) {
                    cur_frame.pc++;
                    bp.wait_target.active = true;
                    bp.wait_target.edge = ev_stmt->edge;
                    bp.wait_target.signal_name = resolved_sig;
                    bp.wait_target.net_id = (size_t)-1;
                    bp.wait_target.target_local = local;
                    bp.wait_target.initial_local_cc = local->change_counter;
                    break;
                }

                size_t net_id = (size_t)-1;
                auto dot_p = resolved_sig.find('.');
                if (dot_p != std::string::npos) {
                    std::string base = resolved_sig.substr(0, dot_p);
                    std::string mem = resolved_sig.substr(dot_p + 1);
                    VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base, bp.scope, engine.evaluator.get_expr_eval().get_current_this(), &bp);
                    if (vif.is_valid_vif) {
                        net_id = engine.resolve_vif_net_id(vif, mem);
                    }
                }
                if (net_id == (size_t)-1) {
                    net_id = engine.get_net_id(bp.scope, resolved_sig);
                }
                if (net_id != (size_t)-1) {
                    cur_frame.pc++;
                    bp.wait_target.active = true;
                    bp.wait_target.edge = ev_stmt->edge;
                    bp.wait_target.signal_name = ev_stmt->signal_name;
                    bp.wait_target.net_id = net_id;
                    bp.wait_target.initial_change_counter = engine.netlist[net_id].change_counter;
                    break;
                }
                cur_frame.pc++;
                continue;
            }

            // Event Trigger inside task: -> e or ->> e (IEEE 1800-2023 Â§15.4)
            if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
                cur_frame.pc++;
                trigger_named_event(trig->event_name, bp.scope, trig->is_nonblocking);
                continue;
            }

            // wait(e.triggered) inside task: (IEEE 1800-2023 Â§15.5)
            if (auto we = dynamic_cast<WaitEventTriggeredStatementNode*>(stmt)) {
                std::string scoped_ev = bp.scope.empty() ? we->event_name : (bp.scope + "." + we->event_name);
                size_t ev_id = (size_t)-1;
                if (engine.named_event_map.find(scoped_ev) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(scoped_ev);
                } else if (engine.named_event_map.find(we->event_name) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(we->event_name);
                }
                cur_frame.pc++;
                if (ev_id != (size_t)-1) {
                    auto& ev = engine.named_events[ev_id];
                    if (ev.last_triggered_time == current_sim_time) {
                        continue;
                    } else {
                        bp.waiting_event_id = ev_id;
                        ev.waiting_pids.push_back(pid);
                        break;
                    }
                }
                continue;
            }

            if (auto wc = dynamic_cast<WaitConditionStatementNode*>(stmt)) {
                LogicVal cval = engine.evaluator.eval_expr(wc->condition.get(), bp.scope);
                if (cval.to_bool()) {
                    cur_frame.pc++;
                    if (wc->body) {
                        engine.evaluator.execute_statement(wc->body.get(), bp);
                    }
                    continue;
                } else {
                    std::vector<uint32_t> cond_nets;
                    bool reads_mem = false;
                    collect_read_nets(wc->condition.get(), bp.scope, engine, cond_nets, reads_mem);
                    if (!cond_nets.empty()) {
                        bp.wait_target.active = true;
                        bp.wait_target.edge = EdgeType::LEVEL;
                        bp.wait_target.net_id = cond_nets[0];
                        size_t canon_id = engine.get_canonical_net_id(cond_nets[0]);
                        bp.wait_target.initial_change_counter = std::max(engine.netlist[cond_nets[0]].change_counter, engine.netlist[canon_id].change_counter);
                    } else {
                        uint64_t wake_time = current_sim_time + 1;
                        bp.is_delayed = true;
                        time_wheel.schedule(wake_time, (uint32_t)pid);
                    }
                    break;
                }
            }

            // Sub-task invocation inside task
            if (auto sub_tcall = dynamic_cast<TaskCallNode*>(stmt)) {
                std::string tname = sub_tcall->task_name;
                std::string scoped_tname = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                if (engine.dpi_import_map.find(scoped_tname) != engine.dpi_import_map.end() ||
                    engine.dpi_import_map.find(tname) != engine.dpi_import_map.end()) {
                    engine.evaluator.execute_statement(stmt, bp);
                    cur_frame.pc++;
                    continue;
                }
                auto dot = tname.rfind('.');
                if (dot != std::string::npos) {
                    std::string var_name = tname.substr(0, dot);
                    std::string method_name = tname.substr(dot + 1);
                    ClassObject* cl_obj = nullptr;
                    if (var_name == "this" || var_name == "super") {
                        cl_obj = engine.evaluator.get_expr_eval().get_current_this();
                    } else {
                        if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                            LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                            if (local && local->is_class_handle) cl_obj = engine.get_class_object(local->value.aval).get();
                        }
                        if (!cl_obj && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* local = it->local_frame.get_var(var_name);
                                if (local && local->is_class_handle) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                            }
                        }
                        if (!cl_obj) {
                            size_t nid = engine.get_net_id(bp.scope, var_name);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                                cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                    }
                    bool has_sub_task = (cl_obj && cl_obj->class_def && cl_obj->class_def->find_task(method_name));
                    if (!has_sub_task && !cl_obj) {
                        std::string cls_name = "";
                        if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                            LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                            if (local && local->is_class_handle) cls_name = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
                        }
                        if (cls_name.empty()) {
                            cls_name = engine.get_class_type(var_name, bp.scope);
                        }
                        if (!cls_name.empty()) {
                            const ClassNode* cls = engine.get_class_def(cls_name);
                            if (cls && cls->find_task(method_name)) has_sub_task = true;
                        }
                    }
                    if (has_sub_task) {
                        invoke_task(bp, sub_tcall);
                        continue;
                    }
                    if (engine.is_queue(var_name, bp.scope) || engine.is_dynamic_array(var_name, bp.scope) || engine.is_assoc_array(var_name, bp.scope) || engine.is_class_handle(var_name, bp.scope) || engine.is_covergroup_handle(var_name, bp.scope) || engine.is_semaphore(var_name, bp.scope) || engine.is_mailbox(var_name, bp.scope) || var_name == "this" || var_name == "super") {
                        engine.evaluator.execute_statement(stmt, bp);
                        if (bp.is_waiting_sync) break;
                        cur_frame.pc++;
                        continue;
                    }
                }
                invoke_task(bp, sub_tcall);
                continue;
            }

            // Var declaration inside task
            if (auto vdecl = dynamic_cast<VarDeclStatementNode*>(stmt)) {
                if (cur_frame.task_node && cur_frame.task_node->is_automatic) {
                    engine.evaluator.execute_statement(stmt, bp);
                } else if (cur_frame.task_node && !engine.initialized_static_tasks.count(cur_frame.task_node)) {
                    engine.evaluator.execute_statement(stmt, bp);
                    engine.initialized_static_tasks.insert(cur_frame.task_node);
                }
                cur_frame.pc++;
                continue;
            }

            if (dynamic_cast<LetStatementNode*>(stmt)) {
                cur_frame.pc++;
                continue;
            }

            // Fork inside task: IEEE 1800-2023 Â§9.3.2
            if (auto fork_stmt = dynamic_cast<ForkStatementNode*>(stmt)) {
                cur_frame.pc++;
                invoke_fork(pid, fork_stmt);
                if (engine.processes[pid].fork_barrier.active) {
                    break;
                }
                continue;
            }

            // Disable fork inside task: IEEE 1800-2023 Â§9.6.2
            if (auto df = dynamic_cast<DisableForkStatementNode*>(stmt)) {
                cur_frame.pc++;
                disable_fork(pid);
                continue;
            }

            // Wait fork inside task: IEEE 1800-2023 Â§9.6.3
            if (auto wf = dynamic_cast<WaitForkStatementNode*>(stmt)) {
                cur_frame.pc++;
                if (has_active_descendants(pid)) {
                    engine.processes[pid].is_waiting_fork = true;
                    break;
                }
                continue;
            }

            // Forever Loop inside task: Inline body and set loop anchor
            if (auto forever_stmt = dynamic_cast<ForeverStatementNode*>(stmt)) {
                std::vector<StatementNode*> new_body;
                for (size_t i = 0; i < cur_frame.pc; ++i) {
                    new_body.push_back(cur_frame.flattened_body[i]);
                }
                cur_frame.loop_start_pc = cur_frame.pc;
                cur_frame.is_looping = true;
                for (auto& s : forever_stmt->body) {
                    flatten_task_statements(s.get(), new_body);
                }
                cur_frame.flattened_body = std::move(new_body);
                continue;
            }

            // Standard statement execution inside task
            std::string saved_scope = bp.scope;
            if (cur_frame.this_obj && cur_frame.this_obj->class_def) {
                bp.scope = cur_frame.this_obj->class_def->name;
            } else if (cur_frame.task_node && !cur_frame.task_node->scope.empty()) {
                bp.scope = cur_frame.task_node->scope;
            }
            engine.evaluator.execute_statement(stmt, bp);
            bp.scope = saved_scope;
            if (bp.is_waiting_sync) break;
            if (cur_frame.returned) {
                continue;
            }
            cur_frame.pc++;
            continue;
        }

        // B. Dynamic Statements (Child Process from Fork)
        if (bp.parent_pid != (size_t)-1) {
            if (bp.is_looping && bp.pc >= bp.dynamic_statements.size()) {
                bp.pc = bp.loop_start_pc;
            }
            if (bp.pc >= bp.dynamic_statements.size()) {
                bp.completed = true;
                notify_parent_child_completed(pid);
                break;
            }

            StatementNode* stmt = bp.dynamic_statements[bp.pc];

            // 1. Procedural In-Body Event Control: @(...)
            if (auto ev_stmt = dynamic_cast<EventControlStatementNode*>(stmt)) {
                std::string resolved_sig = ev_stmt->signal_name;
                for (const auto& idx : ev_stmt->index_exprs) {
                    if (idx) {
                        auto val = engine.evaluator.get_expr_eval().eval(idx.get(), bp.scope);
                        if (val.is_string) {
                            resolved_sig += "[" + val.str_val + "]";
                        } else {
                            resolved_sig += "[" + std::to_string(val.aval) + "]";
                        }
                    }
                }
                std::string scoped_sig = bp.scope.empty() ? resolved_sig : (bp.scope + "." + resolved_sig);
                size_t ev_id = (size_t)-1;
                for (const auto& kv : bp.active_explicit_imports) {
                    if (kv.first == resolved_sig) {
                        std::string qname = kv.second.first + "::" + kv.second.second;
                        if (engine.named_event_map.count(qname)) {
                            ev_id = engine.named_event_map.at(qname);
                            break;
                        }
                    }
                }
                if (ev_id == (size_t)-1) {
                    for (const auto& pkg : bp.active_wildcard_imports) {
                        std::string qname = pkg + "::" + resolved_sig;
                        if (engine.named_event_map.count(qname)) {
                            ev_id = engine.named_event_map.at(qname);
                            break;
                        }
                    }
                }
                if (ev_id == (size_t)-1) {
                    if (engine.named_event_map.find(scoped_sig) != engine.named_event_map.end()) {
                        ev_id = engine.named_event_map.at(scoped_sig);
                    } else if (engine.named_event_map.find(resolved_sig) != engine.named_event_map.end()) {
                        ev_id = engine.named_event_map.at(resolved_sig);
                    }
                }
                if (ev_id == (size_t)-1) {
                    for (const auto& kv : bp.module_explicit_imports) {
                        if (kv.first == resolved_sig) {
                            std::string qname = kv.second.first + "::" + kv.second.second;
                            if (engine.named_event_map.count(qname)) {
                                ev_id = engine.named_event_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (ev_id == (size_t)-1) {
                        for (const auto& pkg : bp.module_wildcard_imports) {
                            std::string qname = pkg + "::" + resolved_sig;
                            if (engine.named_event_map.count(qname)) {
                                ev_id = engine.named_event_map.at(qname);
                                break;
                            }
                        }
                    }
                }
                if (ev_id == (size_t)-1 && (!ev_stmt->index_exprs.empty() || resolved_sig.find('[') != std::string::npos)) {
                    std::string base = ev_stmt->signal_name;
                    std::string scoped_base = bp.scope.empty() ? base : (bp.scope + "." + base);
                    if (engine.named_event_map.count(scoped_base) || engine.named_event_map.count(base)) {
                        ev_id = engine.named_events.size();
                        engine.named_events.push_back({scoped_sig, (uint64_t)-1, {}});
                        engine.named_event_map[scoped_sig] = ev_id;
                        if (engine.named_event_map.find(resolved_sig) == engine.named_event_map.end()) {
                            engine.named_event_map[resolved_sig] = ev_id;
                        }
                    }
                }
                if (ev_id != (size_t)-1) {
                    bp.pc++;
                    bp.waiting_event_id = ev_id;
                    engine.named_events[ev_id].waiting_pids.push_back(pid);
                    break;
                }

                LocalVar* local = nullptr;
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    local = it->local_frame.get_var(resolved_sig);
                    if (local) break;
                }
                if (local) {
                    bp.pc++;
                    bp.wait_target.active = true;
                    bp.wait_target.edge = ev_stmt->edge;
                    bp.wait_target.signal_name = resolved_sig;
                    bp.wait_target.net_id = (size_t)-1;
                    bp.wait_target.target_local = local;
                    bp.wait_target.initial_local_cc = local->change_counter;
                    break;
                }

                size_t net_id = (size_t)-1;
                auto dot_p = resolved_sig.find('.');
                if (dot_p != std::string::npos) {
                    std::string base = resolved_sig.substr(0, dot_p);
                    std::string mem = resolved_sig.substr(dot_p + 1);
                    VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base, bp.scope, engine.evaluator.get_expr_eval().get_current_this(), &bp);
                    if (vif.is_valid_vif) {
                        net_id = engine.resolve_vif_net_id(vif, mem);
                    }
                }
                if (net_id == (size_t)-1) {
                    net_id = engine.get_net_id(bp.scope, resolved_sig);
                }
                if (net_id == (size_t)-1) {
                    bp.pc++;
                    continue;
                }

                bp.pc++;
                bp.wait_target.active = true;
                bp.wait_target.edge = ev_stmt->edge;
                bp.wait_target.signal_name = ev_stmt->signal_name;
                bp.wait_target.net_id = net_id;
                bp.wait_target.initial_change_counter = engine.netlist[net_id].change_counter;
                break;
            }

            // Event Trigger: -> e or ->> e (IEEE 1800-2023 Â§15.4)
            if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
                bp.pc++;
                trigger_named_event(trig->event_name, bp.scope, trig->is_nonblocking);
                continue;
            }

            // wait(e.triggered): (IEEE 1800-2023 Â§15.5)
            if (auto we = dynamic_cast<WaitEventTriggeredStatementNode*>(stmt)) {
                std::string scoped_ev = bp.scope.empty() ? we->event_name : (bp.scope + "." + we->event_name);
                size_t ev_id = (size_t)-1;
                if (engine.named_event_map.find(scoped_ev) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(scoped_ev);
                } else if (engine.named_event_map.find(we->event_name) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(we->event_name);
                }
                bp.pc++;
                if (ev_id != (size_t)-1) {
                    auto& ev = engine.named_events[ev_id];
                    if (ev.last_triggered_time == current_sim_time) {
                        continue;
                    } else {
                        bp.waiting_event_id = ev_id;
                        ev.waiting_pids.push_back(pid);
                        break;
                    }
                }
                continue;
            }

            if (auto wc = dynamic_cast<WaitConditionStatementNode*>(stmt)) {
                LogicVal cval = engine.evaluator.eval_expr(wc->condition.get(), bp.scope);
                if (cval.to_bool()) {
                    bp.pc++;
                    if (wc->body) {
                        engine.evaluator.execute_statement(wc->body.get(), bp);
                    }
                    continue;
                } else {
                    std::vector<uint32_t> cond_nets;
                    bool reads_mem = false;
                    collect_read_nets(wc->condition.get(), bp.scope, engine, cond_nets, reads_mem);
                    if (!cond_nets.empty()) {
                        bp.wait_target.active = true;
                        bp.wait_target.edge = EdgeType::LEVEL;
                        bp.wait_target.net_id = cond_nets[0];
                        size_t canon_id = engine.get_canonical_net_id(cond_nets[0]);
                        bp.wait_target.initial_change_counter = std::max(engine.netlist[cond_nets[0]].change_counter, engine.netlist[canon_id].change_counter);
                    } else {
                        uint64_t wake_time = current_sim_time + 1;
                        bp.is_delayed = true;
                        time_wheel.schedule(wake_time, (uint32_t)pid);
                    }
                    break;
                }
            }

            // 2. Procedural Delay: #delay
            if (auto delay = dynamic_cast<DelayStatementNode*>(stmt)) {
                bp.pc++;
                uint64_t d = delay->delay;
                if (delay->is_time_literal) {
                    double d_ticks = delay->time_fs / (double)engine.global_prec_fs;
                    d = (uint64_t)std::round(d_ticks);
                } else if (delay->delay_expr) {
                    LogicVal dval = engine.evaluator.eval_expr(delay->delay_expr.get(), bp.scope);
                    double raw_d = dval.is_unknown() ? 0.0 : dval.to_real();
                    d = (uint64_t)std::round(raw_d * bp.cached_delay_scale);
                } else if (delay->raw_delay >= 0.0 && engine.global_prec_fs > 0) {
                    d = (uint64_t)std::round(delay->raw_delay * bp.cached_delay_scale);
                }
                uint64_t wake_time = current_sim_time + d;
                bp.is_delayed = true;
                time_wheel.schedule(wake_time, (uint32_t)pid);
                break;
            }

            // 3. Task Invocation: invoke task activation frame
            if (auto tcall = dynamic_cast<TaskCallNode*>(stmt)) {
                std::string tname = tcall->task_name;
                std::string scoped_tname = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                if (engine.dpi_import_map.find(scoped_tname) != engine.dpi_import_map.end() ||
                    engine.dpi_import_map.find(tname) != engine.dpi_import_map.end()) {
                    engine.evaluator.execute_statement(stmt, bp);
                    bp.pc++;
                    continue;
                }
                auto dot = tname.rfind('.');
                if (dot != std::string::npos) {
                    std::string var_name = tname.substr(0, dot);
                    std::string method_name = tname.substr(dot + 1);
                    ClassObject* cl_obj = nullptr;
                    if (var_name == "this" || var_name == "super") {
                        cl_obj = engine.evaluator.get_expr_eval().get_current_this();
                    } else {
                        if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                            LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                            if (local && local->is_class_handle) cl_obj = engine.get_class_object(local->value.aval).get();
                        }
                        if (!cl_obj && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* local = it->local_frame.get_var(var_name);
                                if (local && local->is_class_handle) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                            }
                        }
                        if (!cl_obj) {
                            size_t nid = engine.get_net_id(bp.scope, var_name);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                                cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                    }
                    bool has_task = (cl_obj && cl_obj->class_def && cl_obj->class_def->find_task(method_name));
                    if (!has_task && !cl_obj) {
                        std::string cls_name = "";
                        if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                            LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                            if (local && local->is_class_handle) cls_name = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
                        }
                        if (cls_name.empty()) {
                            cls_name = engine.get_class_type(var_name, bp.scope);
                        }
                        if (!cls_name.empty()) {
                            const ClassNode* cls = engine.get_class_def(cls_name);
                            if (cls && cls->find_task(method_name)) has_task = true;
                        }
                    }
                    if (has_task) {
                        invoke_task(bp, tcall);
                        continue;
                    }
                    if (engine.is_queue(var_name, bp.scope) || engine.is_dynamic_array(var_name, bp.scope) || engine.is_assoc_array(var_name, bp.scope) || engine.is_class_handle(var_name, bp.scope) || engine.is_covergroup_handle(var_name, bp.scope) || engine.is_semaphore(var_name, bp.scope) || engine.is_mailbox(var_name, bp.scope) || var_name == "this" || var_name == "super") {
                        engine.evaluator.execute_statement(stmt, bp);
                        if (bp.is_waiting_sync) break;
                        bp.pc++;
                        continue;
                    }
                }
                invoke_task(bp, tcall);
                continue;
            }

            // 4. Nested Fork: IEEE 1800-2023 Â§9.3.2
            if (auto fork_stmt = dynamic_cast<ForkStatementNode*>(stmt)) {
                bp.pc++;
                invoke_fork(pid, fork_stmt);
                if (engine.processes[pid].fork_barrier.active) {
                    break;
                }
                continue;
            }

            // Disable fork in child: IEEE 1800-2023 Â§9.6.2
            if (auto df = dynamic_cast<DisableForkStatementNode*>(stmt)) {
                bp.pc++;
                disable_fork(pid);
                continue;
            }

            // Wait fork in child: IEEE 1800-2023 Â§9.6.3
            if (auto wf = dynamic_cast<WaitForkStatementNode*>(stmt)) {
                bp.pc++;
                if (has_active_descendants(pid)) {
                    engine.processes[pid].is_waiting_fork = true;
                    break;
                }
                continue;
            }

            // 5. Intra-assignment event / delay
            if (auto assign = dynamic_cast<BlockingAssignNode*>(stmt)) {
                if (assign->has_intra_event) {
                    LogicVal rhs_val = engine.evaluator.eval_expr(assign->rhs.get(), bp.scope);
                    std::string target_name = assign->lhs_targets[0];
                    bp.pc++;

                    size_t trig_net_id = (size_t)-1;
                    std::string scoped_sig = bp.scope.empty() ? assign->intra_signal : (bp.scope + "." + assign->intra_signal);
                    if (engine.net_map.find(scoped_sig) != engine.net_map.end()) trig_net_id = engine.net_map.at(scoped_sig);
                    else if (engine.net_map.find(assign->intra_signal) != engine.net_map.end()) trig_net_id = engine.net_map.at(assign->intra_signal);

                    if (trig_net_id != (size_t)-1) {
                        bp.is_delayed = true;
                        queue_intra_event_blocking(trig_net_id, assign->intra_edge, pid, target_name, bp.scope, rhs_val);
                    }
                    break;
                }
                if (assign->intra_delay > 0) {
                    LogicVal rhs_val = engine.evaluator.eval_expr(assign->rhs.get(), bp.scope);
                    std::string target_name = assign->lhs_targets[0];
                    bp.pc++;
                    uint64_t d_ticks = (bp.cached_delay_scale > 0.0) ? (uint64_t)std::round((double)assign->intra_delay * bp.cached_delay_scale) : assign->intra_delay;
                    uint64_t wake_time = current_sim_time + d_ticks;
                    bp.is_delayed = true;
                    queue_delayed_blocking(wake_time, pid, target_name, bp.scope, rhs_val);
                    break;
                }
            }

            // Forever Loop in child process: Inline body and set loop anchor
            if (auto forever_stmt = dynamic_cast<ForeverStatementNode*>(stmt)) {
                std::vector<StatementNode*> new_dyn;
                for (size_t i = 0; i < bp.pc; ++i) {
                    new_dyn.push_back(bp.dynamic_statements[i]);
                }
                bp.loop_start_pc = bp.pc;
                bp.is_looping = true;
                for (auto& s : forever_stmt->body) {
                    flatten_task_statements(s.get(), new_dyn);
                }
                bp.dynamic_statements = std::move(new_dyn);
                continue;
            }

            // 6. Standard Statement Execution
            engine.evaluator.execute_statement(stmt, bp);
            if (!simulation_active) break;
            if (bp.is_waiting_sync) break;
            bp.pc++;
            continue;
        }

        // C. Top-level Root Process Body Execution
        engine.evaluator.set_current_this(nullptr);
        if (bp.pc >= bp.proc->body.size()) {
            if (bp.is_looping) {
                bp.pc = bp.loop_start_pc;
                if (bp.pc < bp.proc->body.size()) continue;
            } else if (bp.proc->type == ProcessType::ALWAYS) {
                bp.pc = 0;
                if (!bp.proc->body.empty()) continue;
            } else {
                bp.completed = true;
            }
            break;
        }

        auto stmt = bp.proc->body[bp.pc].get();

        if (dynamic_cast<LetStatementNode*>(stmt)) {
            bp.pc++;
            continue;
        }

        // 0. Unwrap any embedded BlockStatementNode in place
        if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
            if (!blk->name.empty()) {
                bp.named_blocks.push_back(blk->name);
            }
            std::vector<std::unique_ptr<StatementNode>> new_body;
            for (size_t i = 0; i < bp.pc; ++i) {
                new_body.push_back(std::move(bp.proc->body[i]));
            }
            for (auto& bs : blk->statements) {
                new_body.push_back(std::move(bs));
            }
            for (size_t i = bp.pc + 1; i < bp.proc->body.size(); ++i) {
                new_body.push_back(std::move(bp.proc->body[i]));
            }
            bp.proc->body = std::move(new_body);
            continue;
        }

        // ForLoopJumpStatementNode execution
        if (auto jump = dynamic_cast<ForLoopJumpStatementNode*>(stmt)) {
            bool cond = true;
            if (jump->condition) {
                cond = engine.evaluator.eval_expr(jump->condition.get(), bp.scope).to_bool();
            }
            if (cond) {
                bp.pc = jump->loop_start_pc;
            } else {
                bp.pc++;
            }
            continue;
        }

        // 0b. Loop unrolling / expansion for ForStatementNode with blocking timing controls
        if (auto for_stmt = dynamic_cast<ForStatementNode*>(stmt)) {
            if (stmt_has_timing_control(for_stmt)) {
                if (for_stmt->init_stmt) {
                    engine.evaluator.execute_statement(for_stmt->init_stmt.get(), bp);
                    for_stmt->init_stmt.reset();
                }
                bool cond = true;
                if (for_stmt->condition) {
                    cond = engine.evaluator.eval_expr(for_stmt->condition.get(), bp.scope).to_bool();
                }
                if (cond) {
                    std::vector<std::unique_ptr<StatementNode>> new_body;
                    new_body.reserve(for_stmt->body.size() + 2 + bp.proc->body.size());
                    for (size_t i = 0; i < bp.pc; ++i) {
                        new_body.push_back(std::move(bp.proc->body[i]));
                    }
                    size_t loop_start = new_body.size();
                    for (auto& s : for_stmt->body) {
                        if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                            for (auto& bs : blk->statements) {
                                if (bs) new_body.push_back(bs->clone());
                            }
                        } else if (s) {
                            new_body.push_back(s->clone());
                        }
                    }
                    if (for_stmt->step_stmt) {
                        new_body.push_back(for_stmt->step_stmt->clone());
                    }
                    std::shared_ptr<ExpressionNode> cond_expr = for_stmt->condition ? for_stmt->condition->clone() : nullptr;
                    new_body.push_back(std::make_unique<ForLoopJumpStatementNode>(cond_expr, loop_start));
                    for (size_t i = bp.pc + 1; i < bp.proc->body.size(); ++i) {
                        new_body.push_back(std::move(bp.proc->body[i]));
                    }
                    bp.proc->body = std::move(new_body);
                    bp.pc = loop_start;
                    continue;
                } else {
                    bp.pc++;
                    continue;
                }
            }
        }

        // 0c. Loop unrolling / expansion for RepeatStatementNode with blocking timing controls
        if (auto rep_stmt = dynamic_cast<RepeatStatementNode*>(stmt)) {
            if (stmt_has_timing_control(rep_stmt)) {
                LogicVal cval = engine.evaluator.eval_expr(rep_stmt->count_expr.get(), bp.scope);
                uint64_t count = cval.is_unknown() ? 0 : cval.aval;
                if (count > 50000) count = 50000;
                std::vector<std::unique_ptr<StatementNode>> new_body;
                new_body.reserve(count * rep_stmt->body.size() + bp.proc->body.size());
                for (size_t i = 0; i < bp.pc; ++i) {
                    new_body.push_back(std::move(bp.proc->body[i]));
                }
                for (uint64_t k = 0; k < count; ++k) {
                    for (auto& s : rep_stmt->body) {
                        if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                            for (auto& bs : blk->statements) {
                                if (bs) new_body.push_back(bs->clone());
                            }
                        } else if (s) {
                            new_body.push_back(s->clone());
                        }
                    }
                }
                for (size_t i = bp.pc + 1; i < bp.proc->body.size(); ++i) {
                    new_body.push_back(std::move(bp.proc->body[i]));
                }
                bp.proc->body = std::move(new_body);
                continue;
            }
        }

        // 1. Procedural In-Body Event Control: @(...)
        if (auto ev_stmt = dynamic_cast<EventControlStatementNode*>(stmt)) {
            std::string resolved_sig = ev_stmt->signal_name;
            for (const auto& idx : ev_stmt->index_exprs) {
                if (idx) {
                    auto val = engine.evaluator.get_expr_eval().eval(idx.get(), bp.scope);
                    if (val.is_string) {
                        resolved_sig += "[" + val.str_val + "]";
                    } else {
                        resolved_sig += "[" + std::to_string(val.aval) + "]";
                    }
                }
            }
            std::string scoped_sig = bp.scope.empty() ? resolved_sig : (bp.scope + "." + resolved_sig);
            size_t ev_id = (size_t)-1;
            for (const auto& kv : bp.active_explicit_imports) {
                if (kv.first == resolved_sig) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.named_event_map.count(qname)) {
                        ev_id = engine.named_event_map.at(qname);
                        break;
                    }
                }
            }
            if (ev_id == (size_t)-1) {
                for (const auto& pkg : bp.active_wildcard_imports) {
                    std::string qname = pkg + "::" + resolved_sig;
                    if (engine.named_event_map.count(qname)) {
                        ev_id = engine.named_event_map.at(qname);
                        break;
                    }
                }
            }
            if (ev_id == (size_t)-1) {
                if (engine.named_event_map.find(scoped_sig) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(scoped_sig);
                } else if (engine.named_event_map.find(resolved_sig) != engine.named_event_map.end()) {
                    ev_id = engine.named_event_map.at(resolved_sig);
                }
            }
            if (ev_id == (size_t)-1) {
                for (const auto& kv : bp.module_explicit_imports) {
                    if (kv.first == resolved_sig) {
                        std::string qname = kv.second.first + "::" + kv.second.second;
                        if (engine.named_event_map.count(qname)) {
                            ev_id = engine.named_event_map.at(qname);
                            break;
                        }
                    }
                }
                if (ev_id == (size_t)-1) {
                    for (const auto& pkg : bp.module_wildcard_imports) {
                        std::string qname = pkg + "::" + resolved_sig;
                        if (engine.named_event_map.count(qname)) {
                            ev_id = engine.named_event_map.at(qname);
                            break;
                        }
                    }
                }
            }
            if (ev_id == (size_t)-1 && (!ev_stmt->index_exprs.empty() || resolved_sig.find('[') != std::string::npos)) {
                std::string base = ev_stmt->signal_name;
                std::string scoped_base = bp.scope.empty() ? base : (bp.scope + "." + base);
                if (engine.named_event_map.count(scoped_base) || engine.named_event_map.count(base)) {
                    ev_id = engine.named_events.size();
                    engine.named_events.push_back({scoped_sig, (uint64_t)-1, {}});
                    engine.named_event_map[scoped_sig] = ev_id;
                    if (engine.named_event_map.find(resolved_sig) == engine.named_event_map.end()) {
                        engine.named_event_map[resolved_sig] = ev_id;
                    }
                }
            }
            if (ev_id != (size_t)-1) {
                bp.pc++;
                bp.waiting_event_id = ev_id;
                engine.named_events[ev_id].waiting_pids.push_back(pid);
                break;
            }

            size_t net_id = (size_t)-1;
            auto dot_p = resolved_sig.find('.');
            if (dot_p != std::string::npos) {
                std::string base = resolved_sig.substr(0, dot_p);
                std::string mem = resolved_sig.substr(dot_p + 1);
                VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base, bp.scope, engine.evaluator.get_expr_eval().get_current_this(), &bp);
                if (vif.id != 0 || !vif.inst_path.empty()) {
                    net_id = engine.resolve_vif_net_id(vif, mem);
                }
            }
            if (net_id == (size_t)-1) {
                net_id = engine.get_net_id(bp.scope, resolved_sig);
            }
            if (net_id == (size_t)-1) {
                bp.pc++;
                continue;
            }

            bp.pc++;
            bp.wait_target.active = true;
            bp.wait_target.edge = ev_stmt->edge;
            bp.wait_target.signal_name = ev_stmt->signal_name;
            bp.wait_target.net_id = net_id;
            bp.wait_target.initial_change_counter = engine.netlist[net_id].change_counter;
            break;
        }

        // Event Trigger: -> e or ->> e (IEEE 1800-2023 Â§15.4)
        if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
            bp.pc++;
            trigger_named_event(trig->event_name, bp.scope, trig->is_nonblocking);
            continue;
        }

        // wait(e.triggered): (IEEE 1800-2023 Â§15.5)
        if (auto we = dynamic_cast<WaitEventTriggeredStatementNode*>(stmt)) {
            std::string scoped_ev = bp.scope.empty() ? we->event_name : (bp.scope + "." + we->event_name);
            size_t ev_id = (size_t)-1;
            if (engine.named_event_map.find(scoped_ev) != engine.named_event_map.end()) {
                ev_id = engine.named_event_map.at(scoped_ev);
            } else if (engine.named_event_map.find(we->event_name) != engine.named_event_map.end()) {
                ev_id = engine.named_event_map.at(we->event_name);
            }
            bp.pc++;
            if (ev_id != (size_t)-1) {
                auto& ev = engine.named_events[ev_id];
                if (ev.last_triggered_time == current_sim_time) {
                    continue;
                } else {
                    bp.waiting_event_id = ev_id;
                    ev.waiting_pids.push_back(pid);
                    break;
                }
            }
            continue;
        }

        if (auto wc = dynamic_cast<WaitConditionStatementNode*>(stmt)) {
            LogicVal cval = engine.evaluator.eval_expr(wc->condition.get(), bp.scope);
            if (cval.to_bool()) {
                bp.pc++;
                if (wc->body) {
                    engine.evaluator.execute_statement(wc->body.get(), bp);
                }
                continue;
            } else {
                std::vector<uint32_t> cond_nets;
                bool reads_mem = false;
                collect_read_nets(wc->condition.get(), bp.scope, engine, cond_nets, reads_mem);
                if (!cond_nets.empty()) {
                    bp.wait_target.active = true;
                    bp.wait_target.edge = EdgeType::LEVEL;
                    bp.wait_target.net_id = cond_nets[0];
                    size_t canon_id = engine.get_canonical_net_id(cond_nets[0]);
                    bp.wait_target.initial_change_counter = std::max(engine.netlist[cond_nets[0]].change_counter, engine.netlist[canon_id].change_counter);
                } else {
                    uint64_t wake_time = current_sim_time + 1;
                    bp.is_delayed = true;
                    time_wheel.schedule(wake_time, (uint32_t)pid);
                }
                break;
            }
        }

        // Cycle Delay Statement: ##N
        if (auto cdelay = dynamic_cast<CycleDelayStatementNode*>(stmt)) {
            bp.pc++;
            int64_t cycles = 1;
            if (cdelay->cycle_expr) {
                LogicVal cval = engine.evaluator.eval_expr(cdelay->cycle_expr.get(), bp.scope);
                cycles = cval.is_unknown() ? 0 : (int64_t)cval.aval;
            }
            if (cycles > 0) {
                size_t cb_id = engine.get_clocking_block_id(cdelay->clocking_name, bp.scope);
                if (cb_id == (size_t)-1) {
                    throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                }
                bp.is_waiting_cycle = true;
                bp.cycle_delay_count = (size_t)cycles;
                bp.clocking_block_id = cb_id;
                break;
            }
            continue;
        }

        // 2. Procedural Delay: #delay
        if (auto delay = dynamic_cast<DelayStatementNode*>(stmt)) {
            bp.pc++;
            uint64_t d = delay->delay;
            if (delay->is_time_literal) {
                double d_ticks = delay->time_fs / (double)engine.global_prec_fs;
                d = (uint64_t)std::round(d_ticks);
            } else if (delay->delay_expr) {
                LogicVal dval = engine.evaluator.eval_expr(delay->delay_expr.get(), bp.scope);
                double raw_d = dval.is_unknown() ? 0.0 : dval.to_real();
                d = (uint64_t)std::round(raw_d * bp.cached_delay_scale);
            } else if (delay->raw_delay >= 0.0 && engine.global_prec_fs > 0) {
                d = (uint64_t)std::round(delay->raw_delay * bp.cached_delay_scale);
            }
            uint64_t wake_time = current_sim_time + d;
            bp.is_delayed = true;
            time_wheel.schedule(wake_time, (uint32_t)pid);
            break;
        }

        // 3. Task Invocation: invoke task activation frame
        if (auto tcall = dynamic_cast<TaskCallNode*>(stmt)) {
            std::string tname = tcall->task_name;
            std::string scoped_tname = bp.scope.empty() ? tname : (bp.scope + "." + tname);
            if (engine.dpi_import_map.find(scoped_tname) != engine.dpi_import_map.end() ||
                engine.dpi_import_map.find(tname) != engine.dpi_import_map.end()) {
                engine.evaluator.execute_statement(stmt, bp);
                bp.pc++;
                continue;
            }
            auto dot = tname.rfind('.');
            if (dot != std::string::npos) {
                std::string var_name = tname.substr(0, dot);
                std::string method_name = tname.substr(dot + 1);
                ClassObject* cl_obj = nullptr;
                if (var_name == "this" || var_name == "super") {
                    cl_obj = engine.evaluator.get_expr_eval().get_current_this();
                } else {
                    if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                        LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                        if (local && local->is_class_handle) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(var_name);
                            if (local && local->is_class_handle) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(bp.scope, var_name);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                }
                bool has_task = (cl_obj && cl_obj->class_def && cl_obj->class_def->find_task(method_name));
                if (!has_task && !cl_obj) {
                    std::string cls_name = "";
                    if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                        LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                        if (local && local->is_class_handle) cls_name = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
                    }
                    if (cls_name.empty()) {
                        cls_name = engine.get_class_type(var_name, bp.scope);
                    }
                    if (!cls_name.empty()) {
                        const ClassNode* cls = engine.get_class_def(cls_name);
                        if (cls && cls->find_task(method_name)) has_task = true;
                    }
                }
                if (has_task) {
                    invoke_task(bp, tcall);
                    continue;
                }
                if (engine.is_queue(var_name, bp.scope) || engine.is_dynamic_array(var_name, bp.scope) || engine.is_assoc_array(var_name, bp.scope) || engine.is_class_handle(var_name, bp.scope) || engine.is_covergroup_handle(var_name, bp.scope) || engine.is_semaphore(var_name, bp.scope) || engine.is_mailbox(var_name, bp.scope) || var_name == "this" || var_name == "super") {
                    engine.evaluator.execute_statement(stmt, bp);
                    if (bp.is_waiting_sync) break;
                    bp.pc++;
                    continue;
                }
            }
            invoke_task(bp, tcall);
            continue;
        }

        // 4. Fork / Join Statements: IEEE 1800-2023 Â§9.3.2
        if (auto fork_stmt = dynamic_cast<ForkStatementNode*>(stmt)) {
            bp.pc++;
            invoke_fork(pid, fork_stmt);
            if (engine.processes[pid].fork_barrier.active) {
                break;
            }
            continue;
        }

        // Disable fork: IEEE 1800-2023 Â§9.6.2
        if (auto df = dynamic_cast<DisableForkStatementNode*>(stmt)) {
            bp.pc++;
            disable_fork(pid);
            continue;
        }

        // Wait fork: IEEE 1800-2023 Â§9.6.3
        if (auto wf = dynamic_cast<WaitForkStatementNode*>(stmt)) {
            bp.pc++;
            if (has_active_descendants(pid)) {
                engine.processes[pid].is_waiting_fork = true;
                break;
            }
            continue;
        }

        // 5. Forever Loop: Inline body and set loop anchor
        if (auto forever_stmt = dynamic_cast<ForeverStatementNode*>(stmt)) {
            std::vector<std::unique_ptr<StatementNode>> new_body;
            for (size_t i = 0; i < bp.pc; ++i) {
                new_body.push_back(std::move(bp.proc->body[i]));
            }
            bp.loop_start_pc = bp.pc;
            bp.is_looping = true;

            for (auto& s : forever_stmt->body) {
                if (auto blk_inner = dynamic_cast<BlockStatementNode*>(s.get())) {
                    for (auto& bs : blk_inner->statements) {
                        new_body.push_back(std::move(bs));
                    }
                } else {
                    new_body.push_back(std::move(s));
                }
            }
            bp.proc->body = std::move(new_body);
            continue;
        }

        if (auto df = dynamic_cast<DumpFileStatementNode*>(stmt)) {
            std::string fname = df->filename.empty() ? (engine.get_work_dir() + "/waves.vcd") : df->filename;
            engine.vcd_dumper.enable(fname);
            bp.pc++;
            continue;
        }

        if (auto dv = dynamic_cast<DumpVarsStatementNode*>(stmt)) {
            engine.vcd_dumper.set_levels(dv->levels);
            engine.vcd_dumper.init_header(engine.netlist, current_sim_time);
            bp.pc++;
            continue;
        }

        // IEEE 1800-2023 Â§10.6.2: Blocking Assignment with Intra-Assignment Event Control
        if (auto assign = dynamic_cast<BlockingAssignNode*>(stmt)) {
            if (assign->has_intra_event) {
                LogicVal rhs_val = engine.evaluator.eval_expr(assign->rhs.get(), bp.scope);
                std::string target_name = assign->lhs_targets[0];
                bp.pc++;

                size_t trig_net_id = (size_t)-1;
                std::string scoped_sig = bp.scope.empty() ? assign->intra_signal : (bp.scope + "." + assign->intra_signal);
                if (engine.net_map.find(scoped_sig) != engine.net_map.end()) trig_net_id = engine.net_map.at(scoped_sig);
                else if (engine.net_map.find(assign->intra_signal) != engine.net_map.end()) trig_net_id = engine.net_map.at(assign->intra_signal);

                if (trig_net_id != (size_t)-1) {
                    bp.is_delayed = true;
                    queue_intra_event_blocking(trig_net_id, assign->intra_edge, pid, target_name, bp.scope, rhs_val);
                }
                break;
            }
        }

        // 6. IEEE 1800-2023 §10.6.1: Blocking Assignment with Intra-Assignment Delay
        if (auto assign = dynamic_cast<BlockingAssignNode*>(stmt)) {
            if (assign->intra_delay > 0) {
                LogicVal rhs_val = engine.evaluator.eval_expr(assign->rhs.get(), bp.scope);
                std::string target_name = assign->lhs_targets[0];
                bp.pc++;
                uint64_t d_ticks = (bp.cached_delay_scale > 0.0) ? (uint64_t)std::round((double)assign->intra_delay * bp.cached_delay_scale) : assign->intra_delay;
                uint64_t wake_time = current_sim_time + d_ticks;
                bp.is_delayed = true;
                queue_delayed_blocking(wake_time, pid, target_name, bp.scope, rhs_val);
                break;
            }
        }

        // 7. Standard Statement Execution
        engine.evaluator.execute_statement(stmt, bp);
        if (!simulation_active) break;
        if (bp.is_waiting_sync) break;
        bp.pc++;
    }

    engine.evaluator.set_current_this(nullptr);
    engine.evaluator.set_current_process(nullptr);
}

void StratifiedScheduler::execute_time_slot_delta_loop() {
    bool activity = true;
    size_t loop_guard = 0;
    const size_t MAX_DELTA_ITERS = 100;

    while (activity && loop_guard < MAX_DELTA_ITERS) {
        activity = false;

        // 1. Active Region Delta Loop
        bool active_activity = true;
        size_t active_guard = 0;
        while (active_activity && active_guard < 50) {
            active_activity = false;

            propagate_comb();
            if (evaluate_timing_checks()) {
                active_activity = true;
            }
            if (evaluate_sequential_blocks()) {
                active_activity = true;
                propagate_comb();
            }
            evaluate_clocking_blocks();
            evaluate_covergroup_events();

            if (trigger_intra_event_nbas()) {
                active_activity = true;
            }

            if (trigger_intra_event_blocking()) {
                active_activity = true;
                propagate_comb();
            }

            if (resume_waiting_processes(false /* active only */)) {
                active_activity = true;
                propagate_comb();
            }

            if (!pending_event_active_pids.empty()) {
                auto pids = std::move(pending_event_active_pids);
                pending_event_active_pids.clear();
                for (uint32_t p : pids) {
                    if (p < engine.processes.size() && !engine.processes[p].completed) {
                        step_process(p);
                        active_activity = true;
                    }
                }
                propagate_comb();
            }

            active_guard++;
        }

        // 2. NBA Region
        if (commit_nba_updates()) {
            activity = true;
            propagate_comb();
        }

        // 3. Observed Region
        if (evaluate_sva_assertions()) {
            activity = true;
            propagate_comb();
        }

        // 4. Reactive Region (IEEE 1800-2023 Â§24)
        bool reactive_activity = false;
        if (!due_reactive_pids.empty()) {
            auto pids = std::move(due_reactive_pids);
            due_reactive_pids.clear();
            for (uint32_t pid : pids) {
                if (!simulation_active) break;
                step_process(pid);
                reactive_activity = true;
            }
        }

        if (resume_waiting_processes(true /* reactive only */)) {
            reactive_activity = true;
        }

        if (reactive_activity) {
            activity = true;
            propagate_comb();
        }

        check_program_completion();

        loop_guard++;
    }

    if (loop_guard >= MAX_DELTA_ITERS) {
        std::cerr << "\n[CAS RUNTIME ERROR] Delta cycle limit exceeded (100 delta cycles at T="
                  << current_sim_time << " ns).\n"
                  << "Possible causes: combinatorial feedback loop or oscillating sequential event.\n";
        terminate();
    }
}

void StratifiedScheduler::run_simulation() {
    AsyncTraceBuffer::instance().start();
    current_sim_time = 0;
    simulation_active = true;
    VpiRuntime::dispatch_time_callbacks(0);

    rca_enqueued.assign(engine.resolved_continuous_assigns.size(), 1);
    dirty_rcas.clear();
    dirty_rcas.reserve(engine.resolved_continuous_assigns.size());
    for (uint32_t i = 0; i < engine.resolved_continuous_assigns.size(); ++i) {
        dirty_rcas.push_back(i);
    }

    comb_proc_enqueued.assign(engine.processes.size(), 0);
    dirty_comb_procs.clear();
    init_scheduler();
    slice_binding_enqueued.assign(engine.slice_bindings.size(), 1);
    dirty_slice_bindings.clear();
    dirty_slice_bindings.reserve(engine.slice_bindings.size());
    for (uint32_t i = 0; i < engine.slice_bindings.size(); ++i) {
        dirty_slice_bindings.push_back(i);
    }
    comb_dirty = true;

    for (auto& n : engine.netlist) {
        n.prev_value = n.value;
        n.modified = false;
        n.changed_in_current_sim_time = false;
    }

    for (auto& bp : engine.processes) {
        bp.fired_in_time_slot = false;
    }
    native_seq_fired_in_time_slot = false;
    for (auto& cb : engine.clocking_blocks) {
        cb.fired_in_time_slot = false;
    }
    for (auto& asrt : engine.sva_assertions) {
        asrt.fired_in_time_slot = false;
    }
    for (uint64_t hid : engine.event_triggered_covergroups) {
        if (auto inst = engine.get_covergroup_instance(hid)) {
            inst->fired_in_time_slot = false;
        }
    }
    capture_preponed_samples();
    for (auto& cb : engine.clocking_blocks) {
        for (auto& kv : cb.signals) {
            if (kv.second.direction == "input" || kv.second.direction == "inout") {
                if (kv.second.net_id < engine.netlist.size()) {
                    kv.second.sampled_value = engine.netlist[kv.second.net_id].value;
                }
            }
        }
    }

    propagate_comb();

    size_t num_root_processes = engine.processes.size();
    for (size_t i = 0; i < num_root_processes; ++i) {
        if (engine.processes[i].parent_pid != (size_t)-1) continue;
        if (engine.processes[i].is_reactive) continue;
        if (engine.processes[i].proc->type == ProcessType::INITIAL || 
            engine.processes[i].proc->type == ProcessType::ALWAYS) {
            step_process(i);
            propagate_comb();
        }
    }

    // IEEE 1800-2023 §9.2.2.2.2: The always_comb procedure executes once at simulation time zero,
    // after all initial and always blocks have been started so that the outputs of the procedure
    // are consistent with the inputs.
    for (uint32_t i = 0; i < engine.processes.size(); ++i) {
        if (engine.processes[i].proc && (engine.processes[i].proc->type == ProcessType::COMBINATIONAL ||
                                         engine.processes[i].proc->is_always_comb ||
                                         engine.processes[i].proc->is_always_latch)) {
            if (!comb_proc_enqueued[i]) {
                comb_proc_enqueued[i] = 1;
                dirty_comb_procs.push_back(i);
            }
        }
    }
    propagate_comb();

    for (size_t i = 0; i < num_root_processes; ++i) {
        if (engine.processes[i].parent_pid != (size_t)-1) continue;
        if (engine.processes[i].is_reactive) {
            if (engine.processes[i].proc->type == ProcessType::INITIAL || 
                engine.processes[i].proc->type == ProcessType::ALWAYS) {
                due_reactive_pids.push_back((uint32_t)i);
            }
        }
    }

    transfer_due_delayed_updates(0);
    execute_time_slot_delta_loop();
    engine.preload_dram_elf();

    engine.vcd_dumper.dump_sample(engine.netlist, current_sim_time);
    engine.evaluator.check_monitor();

    for (auto& n : engine.netlist) {
        n.commit_time_slot();
    }

    uint64_t sim_step_count = 0;
    std::vector<uint32_t> due_active_pids;
    due_active_pids.reserve(32);
    while (simulation_active && !time_wheel.empty()) {
        if (engine.max_cycles > 0 && sim_step_count >= engine.max_cycles) {
            simulation_active = false;
            break;
        }
        uint64_t slot_time = time_wheel.next_time();
        current_sim_time = slot_time;
        VpiRuntime::dispatch_time_callbacks(slot_time);
        sim_step_count++;
        if (sim_step_count % 50000 == 0) {
            if (auto os = engine.get_sim_log()) {
                *os << "[CAS PROGRESS] Time: " << current_sim_time << " ns (" << sim_step_count << " steps)\n";
            }
        }

        for (auto& n : engine.netlist) {
            if (n.changed_in_current_sim_time) n.changed_in_current_sim_time = false;
        }
        transfer_due_delayed_updates(slot_time);

        for (auto& bp : engine.processes) {
            bp.fired_in_time_slot = false;
        }
        native_seq_fired_in_time_slot = false;
        if (!engine.clocking_blocks.empty()) {
            for (auto& cb : engine.clocking_blocks) {
                cb.fired_in_time_slot = false;
            }
        }
        if (!engine.sva_assertions.empty()) {
            for (auto& asrt : engine.sva_assertions) {
                asrt.fired_in_time_slot = false;
            }
        }
        if (!engine.event_triggered_covergroups.empty()) {
            for (uint64_t hid : engine.event_triggered_covergroups) {
                if (auto inst = engine.get_covergroup_instance(hid)) {
                    inst->fired_in_time_slot = false;
                }
            }
        }
        capture_preponed_samples();

        // 1. Active Region: Drain events for current timestamp
        due_active_pids.clear();
        due_reactive_pids.clear();
        while (!time_wheel.empty() && time_wheel.next_time() == slot_time && simulation_active) {
            SimEvent ev = time_wheel.pop();
            if (ev.process_id != UINT32_MAX) {
                if (ev.process_id < engine.processes.size()) {
                    engine.processes[ev.process_id].is_delayed = false;
                    if (engine.processes[ev.process_id].is_reactive) {
                        due_reactive_pids.push_back(ev.process_id);
                    } else {
                        due_active_pids.push_back(ev.process_id);
                    }
                }
            }
        }

        for (uint32_t pid : due_active_pids) {
            if (!simulation_active) break;
            step_process(pid);
        }

        if (!simulation_active) break;

        // 2. NBA Region: Transfer matured delayed NBAs into nba_queue so they commit in the NBA region
        if (!delayed_nba_queue.empty()) {
            auto it = delayed_nba_queue.find(slot_time);
            if (it != delayed_nba_queue.end()) {
                for (const auto& item : it->second) {
                    nba_queue.push_back(item);
                }
                delayed_nba_queue.erase(it);
            }
        }

        if (!delayed_nba_mem_queue.empty()) {
            auto mit = delayed_nba_mem_queue.find(slot_time);
            if (mit != delayed_nba_mem_queue.end()) {
                for (const auto& item : mit->second) {
                    nba_mem_queue.push_back(item);
                }
                delayed_nba_mem_queue.erase(mit);
            }
        }

        // Handle due delayed blocking assignments (which wake processes in Active)
        if (!delayed_blocking_queue.empty()) {
            auto bit = delayed_blocking_queue.find(slot_time);
            if (bit != delayed_blocking_queue.end()) {
                for (const auto& b_item : bit->second) {
                    size_t net_id = engine.get_net_id(b_item.scope, b_item.target_name);
                    if (net_id != (size_t)-1) {
                        LogicVal old_v = engine.netlist[net_id].value;
                        LogicVal casted = (engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                            ? b_item.val
                            : LogicOps::cast_width(b_item.val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                        engine.netlist[net_id].set(casted);
                        if (net_id < native_nets_u64.size()) {
                            native_nets_u64[net_id] = casted.aval;
                        }
                        if (net_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[net_id]) {
                                if (other_id != net_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(casted);
                                    if (other_id < native_nets_u64.size()) native_nets_u64[other_id] = casted.aval;
                                }
                            }
                        }
                        if (engine.netlist[net_id].value != old_v) {
                            notify_net_changed(net_id);
                        }
                    }
                    if (b_item.pid < engine.processes.size()) {
                        engine.processes[b_item.pid].is_delayed = false;
                    }
                    step_process(b_item.pid);
                }
                delayed_blocking_queue.erase(bit);
            }
        }

        execute_time_slot_delta_loop();

        engine.vcd_dumper.dump_sample(engine.netlist, current_sim_time);
        engine.evaluator.check_monitor();

        for (auto& n : engine.netlist) {
            if (n.modified) n.commit_time_slot();
        }
    }
    execute_final_processes();
    AsyncTraceBuffer::instance().flush();
    AsyncTraceBuffer::instance().stop();
    for (auto& pair : engine.open_files) {
        if (pair.second.stream) {
            pair.second.stream->flush();
        }
        if (pair.second.fp) {
            std::fflush(pair.second.fp);
        }
    }
    if (auto os = engine.get_sim_log()) {
        *os << "[PROFILE] slice_ms=" << t_slice_ms << " rca_ms=" << t_rca_ms << " proc_ms=" << t_proc_ms << "\n";
    }
}
