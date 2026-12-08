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
    const bool cas_prof_on = CasNativeProfile::instance().enabled;
    auto& cas_prof = CasNativeProfile::instance();

    while (activity && loop_guard < MAX_DELTA_ITERS) {
        activity = false;

        // 1. Active Region Delta Loop
        bool active_activity = true;
        size_t active_guard = 0;
        while (active_activity && active_guard < 50) {
            active_activity = false;

            propagate_comb();
            auto t0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
            if (evaluate_timing_checks()) {
                active_activity = true;
            }
            if (cas_prof_on) cas_prof.timing_clocking_intra_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();

            auto t1 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
            bool seq_act = evaluate_sequential_blocks();
            if (cas_prof_on) cas_prof.eval_seq_total_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t1).count();
            if (seq_act) {
                active_activity = true;
                propagate_comb();
            }

            auto t2 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
            evaluate_clocking_blocks();
            evaluate_covergroup_events();

            if (trigger_intra_event_nbas()) {
                active_activity = true;
            }

            bool intra_blk = trigger_intra_event_blocking();
            if (cas_prof_on) cas_prof.timing_clocking_intra_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t2).count();
            if (intra_blk) {
                active_activity = true;
                propagate_comb();
            }

            auto t3 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
            bool res_act = resume_waiting_processes(false /* active only */);
            if (cas_prof_on) cas_prof.resume_wait_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t3).count();
            if (res_act) {
                active_activity = true;
                propagate_comb();
            }

            if (!pending_event_active_pids.empty()) {
                auto t4 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
                auto pids = std::move(pending_event_active_pids);
                pending_event_active_pids.clear();
                for (uint32_t p : pids) {
                    if (p < engine.processes.size() && !engine.processes[p].completed) {
                        step_process(p);
                        active_activity = true;
                    }
                }
                if (cas_prof_on) cas_prof.pending_active_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t4).count();
                propagate_comb();
            }

            active_guard++;
        }

        // 2. NBA Region
        auto t5 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        bool nba_act = commit_nba_updates();
        if (cas_prof_on) cas_prof.commit_nba_total_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t5).count();
        if (nba_act) {
            activity = true;
            propagate_comb();
        }

        // 3. Observed Region
        auto t6 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        bool sva_act = evaluate_sva_assertions();
        if (cas_prof_on) cas_prof.sva_eval_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t6).count();
        if (sva_act) {
            activity = true;
            propagate_comb();
        }

        // 4. Reactive Region (IEEE 1800-2023 Â§24)
        bool reactive_activity = false;
        if (!due_reactive_pids.empty()) {
            auto t7 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
            auto pids = std::move(due_reactive_pids);
            due_reactive_pids.clear();
            for (uint32_t pid : pids) {
                if (!simulation_active) break;
                step_process(pid);
                reactive_activity = true;
            }
            if (cas_prof_on) cas_prof.reactive_step_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t7).count();
        }

        auto t8 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        bool res_react = resume_waiting_processes(true /* reactive only */);
        if (cas_prof_on) cas_prof.resume_wait_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t8).count();
        if (res_react) {
            reactive_activity = true;
        }

        if (reactive_activity) {
            activity = true;
            propagate_comb();
        }

        auto t9 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        check_program_completion();
        if (cas_prof_on) cas_prof.check_prog_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t9).count();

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
    engine.slot_modified_nets.clear();

    uint64_t sim_step_count = 0;
    std::vector<uint32_t> due_active_pids;
    due_active_pids.reserve(32);
    const bool cas_prof_on = CasNativeProfile::instance().enabled;
    auto& cas_prof = CasNativeProfile::instance();
    auto sim_t_start = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
    while (simulation_active && !time_wheel.empty()) {
        if (engine.max_cycles > 0 && sim_step_count >= engine.max_cycles) {
            simulation_active = false;
            break;
        }
        auto tp_slot0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        uint64_t slot_time = time_wheel.next_time();
        current_sim_time = slot_time;
        VpiRuntime::dispatch_time_callbacks(slot_time);
        sim_step_count++;
        if (sim_step_count % 50000 == 0) {
            if (auto os = engine.get_sim_log()) {
                *os << "[CAS PROGRESS] Time: " << current_sim_time << " ns (" << sim_step_count << " steps)\n";
            }
        }

        for (uint32_t nid : engine.slot_changed_nets) {
            engine.netlist[nid].changed_in_current_sim_time = false;
        }
        engine.slot_changed_nets.clear();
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
        if (cas_prof_on) cas_prof.slot_prep_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_slot0).count();

        // 1. Active Region: Drain events for current timestamp
        auto tp_pop0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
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
        if (cas_prof_on) cas_prof.time_wheel_pop_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_pop0).count();

        auto tp_due0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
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
                    mark_nba_queued(item.net_id);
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

        if (cas_prof_on) cas_prof.step_proc_due_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_due0).count();
        execute_time_slot_delta_loop();

        auto tp_vcd0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        engine.vcd_dumper.dump_sample(engine.netlist, current_sim_time);
        if (cas_prof_on) cas_prof.vcd_dump_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_vcd0).count();

        auto tp_mon0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        engine.evaluator.check_monitor();
        if (cas_prof_on) cas_prof.check_monitor_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_mon0).count();

        auto tp_nc0 = cas_prof_on ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
        for (uint32_t nid : engine.slot_modified_nets) {
            auto& n = engine.netlist[nid];
            if (n.modified) n.commit_time_slot();
        }
        engine.slot_modified_nets.clear();
        if (cas_prof_on) cas_prof.net_commit_scan_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp_nc0).count();
    }
    if (cas_prof_on) cas_prof.sim_total_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - sim_t_start).count();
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
    extern void cas_print_rt_audit_report();
    cas_print_rt_audit_report();
    if (CasNativeProfile::instance().enabled) {
        auto& p = CasNativeProfile::instance();
        double accounted = p.slot_prep_ms + p.time_wheel_pop_ms + p.step_proc_due_ms +
                           p.propagate_comb_ms + p.eval_seq_total_ms + p.timing_clocking_intra_ms +
                           p.resume_wait_ms + p.pending_active_ms + p.commit_nba_total_ms +
                           p.sva_eval_ms + p.reactive_step_ms + p.check_prog_ms +
                           p.vcd_dump_ms + p.check_monitor_ms + p.net_commit_scan_ms;
        double other_ms = p.sim_total_ms - accounted;
        std::cout << "[CAS_NATIVE_PROFILE]\n"
                  << "  sim_total_ms          = " << p.sim_total_ms << " (accounted=" << accounted << ", other=" << other_ms << ")\n"
                  << "  sim_step_count        = " << sim_step_count << "\n"
                  << "  delta_cycles          = " << delta_cycles_count << "\n"
                  << "  nba_commits           = " << nba_commits_count << "\n"
                  << "  slot_prep_ms          = " << p.slot_prep_ms << "\n"
                  << "  time_wheel_pop_ms     = " << p.time_wheel_pop_ms << "\n"
                  << "  step_proc_due_ms      = " << p.step_proc_due_ms << "\n"
                  << "  eval_seq_total_ms     = " << p.eval_seq_total_ms << "\n"
                  << "    seq_native_ms       = " << p.seq_native_ms << " (calls=" << p.seq_native_calls << ")\n"
                  << "    seq_fallback_ms     = " << p.seq_fallback_ms << " (calls=" << p.seq_fallback_calls << ")\n"
                  << "  commit_nba_total_ms   = " << p.commit_nba_total_ms << " (inner=" << p.commit_nba_ms << ")\n"
                  << "  propagate_comb_ms     = " << p.propagate_comb_ms << "\n"
                  << "    comb_topo_ms        = " << p.comb_topo_ms << "\n"
                  << "    comb_slice_ms       = " << p.comb_slice_ms << "\n"
                  << "    rca_native_ms       = " << p.comb_rca_native_ms << " (calls=" << p.rca_native_calls << ")\n"
                  << "    rca_bc_ms           = " << p.comb_rca_bc_ms << " (calls=" << p.rca_bc_calls << ")\n"
                  << "    rca_ast_ms          = " << p.comb_rca_ast_ms << " (calls=" << p.rca_ast_calls << ")\n"
                  << "    proc_native_ms      = " << p.comb_proc_native_ms << " (calls=" << p.proc_native_calls << ")\n"
                  << "    proc_bc_ms          = " << p.comb_proc_bc_ms << " (calls=" << p.proc_bc_calls << ")\n"
                  << "    proc_ast_ms         = " << p.comb_proc_ast_ms << " (calls=" << p.proc_ast_calls << ")\n"
                  << "  timing_clk_intra_ms   = " << p.timing_clocking_intra_ms << "\n"
                  << "  resume_wait_ms        = " << p.resume_wait_ms << "\n"
                  << "  pending_active_ms     = " << p.pending_active_ms << "\n"
                  << "  sva_eval_ms           = " << p.sva_eval_ms << "\n"
                  << "  reactive_step_ms      = " << p.reactive_step_ms << "\n"
                  << "  check_prog_ms         = " << p.check_prog_ms << "\n"
                  << "  vcd_dump_ms           = " << p.vcd_dump_ms << "\n"
                  << "  check_monitor_ms      = " << p.check_monitor_ms << "\n"
                  << "  net_commit_scan_ms    = " << p.net_commit_scan_ms << "\n";
        if (p.audit_hot_procs && !p.hot_proc_native.empty()) {
            std::vector<std::tuple<double, uint64_t, uint32_t>> top_native;
            top_native.reserve(p.hot_proc_native.size());
            for (const auto& kv : p.hot_proc_native) {
                top_native.emplace_back(kv.second.second, kv.second.first, kv.first);
            }
            std::sort(top_native.begin(), top_native.end(), [](const auto& a, const auto& b) {
                return std::get<0>(a) > std::get<0>(b);
            });
            std::cout << "[HOT_PROC_NATIVE_TOP15]\n";
            for (size_t i = 0; i < top_native.size() && i < 15; ++i) {
                double ms = std::get<0>(top_native[i]);
                uint64_t calls = std::get<1>(top_native[i]);
                uint32_t pid = std::get<2>(top_native[i]);
                std::string scope = (pid < engine.processes.size()) ? engine.processes[pid].scope : "?";
                std::cout << "  #" << (i + 1) << " pid=" << pid << " calls=" << calls
                          << " ms=" << ms << " scope=" << scope << "\n";
            }
        }
        if (p.audit_hot_procs && !p.hot_seq_fb.empty()) {
            std::vector<std::tuple<double, uint64_t, uint32_t>> top_seq;
            top_seq.reserve(p.hot_seq_fb.size());
            for (const auto& kv : p.hot_seq_fb) {
                top_seq.emplace_back(kv.second.second, kv.second.first, kv.first);
            }
            std::sort(top_seq.begin(), top_seq.end(), [](const auto& a, const auto& b) {
                return std::get<0>(a) > std::get<0>(b);
            });
            std::cout << "[HOT_SEQ_FB_TOP15] ast_proc=(" << p.seq_fb_ast_proc_calls << " calls, " << p.seq_fb_ast_proc_ms
                      << " ms) interp=(" << p.seq_fb_interp_calls << " calls, " << p.seq_fb_interp_ms << " ms)\n";
            for (size_t i = 0; i < top_seq.size() && i < 15; ++i) {
                double ms = std::get<0>(top_seq[i]);
                uint64_t calls = std::get<1>(top_seq[i]);
                uint32_t pid = std::get<2>(top_seq[i]);
                std::string scope = (pid < engine.processes.size()) ? engine.processes[pid].scope : "?";
                const char* kind = (pid < native_dispatch.ast_proc_count && native_dispatch.ast_proc_table[pid] != nullptr) ? "ast_proc" : "interp";
                std::cout << "  #" << (i + 1) << " pid=" << pid << " kind=" << kind << " calls=" << calls
                          << " ms=" << ms << " scope=" << scope << "\n";
            }
        }
        if (p.audit_hot_procs && !p.hot_proc_ast.empty()) {
            std::vector<std::tuple<double, uint64_t, uint32_t>> top_procs;
            top_procs.reserve(p.hot_proc_ast.size());
            for (const auto& kv : p.hot_proc_ast) {
                top_procs.emplace_back(kv.second.second, kv.second.first, kv.first);
            }
            std::sort(top_procs.begin(), top_procs.end(), [](const auto& a, const auto& b) {
                return std::get<0>(a) > std::get<0>(b);
            });
            std::cout << "[HOT_PROC_AST_TOP15]\n";
            for (size_t i = 0; i < top_procs.size() && i < 15; ++i) {
                double ms = std::get<0>(top_procs[i]);
                uint64_t calls = std::get<1>(top_procs[i]);
                uint32_t pid = std::get<2>(top_procs[i]);
                std::string scope = (pid < engine.processes.size()) ? engine.processes[pid].scope : "?";
                std::string first_stmt = "?";
                if (pid < engine.processes.size() && engine.processes[pid].proc && !engine.processes[pid].proc->body.empty()) {
                    first_stmt = typeid(*engine.processes[pid].proc->body[0]).name();
                }
                std::cout << "  #" << (i + 1) << " pid=" << pid << " calls=" << calls
                          << " ms=" << ms << " scope=" << scope << " stmt0=" << first_stmt << "\n";
            }
        }
        if (p.audit_hot_procs && !p.hot_rca_ast.empty()) {
            std::vector<std::tuple<double, uint64_t, uint32_t>> top_rcas;
            top_rcas.reserve(p.hot_rca_ast.size());
            for (const auto& kv : p.hot_rca_ast) {
                top_rcas.emplace_back(kv.second.second, kv.second.first, kv.first);
            }
            std::sort(top_rcas.begin(), top_rcas.end(), [](const auto& a, const auto& b) {
                return std::get<0>(a) > std::get<0>(b);
            });
            std::cout << "[HOT_RCA_AST_TOP15]\n";
            for (size_t i = 0; i < top_rcas.size() && i < 15; ++i) {
                double ms = std::get<0>(top_rcas[i]);
                uint64_t calls = std::get<1>(top_rcas[i]);
                uint32_t rca_idx = std::get<2>(top_rcas[i]);
                std::string tname = "?";
                uint32_t tw = 0, net_w = 0;
                std::string rhs_t = "?";
                if (rca_idx < engine.resolved_continuous_assigns.size()) {
                    const auto& r = engine.resolved_continuous_assigns[rca_idx];
                    tw = r.target.width;
                    if (r.target.net_id < engine.netlist.size()) {
                        tname = engine.netlist[r.target.net_id].name;
                        net_w = engine.netlist[r.target.net_id].width;
                    }
                    if (!r.drivers.empty() && r.drivers[0].rhs) rhs_t = typeid(*r.drivers[0].rhs).name();
                }
                std::cout << "  #" << (i + 1) << " rca=" << rca_idx << " calls=" << calls
                          << " ms=" << ms << " target=" << tname << " tw=" << tw << " net_w=" << net_w << " rhs=" << rhs_t << "\n";
            }
        }
    }
}
