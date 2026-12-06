#include "scheduler_internal.hpp"

void StratifiedScheduler::schedule_event(uint64_t wake_time, uint32_t pid) {
    time_wheel.schedule(wake_time, pid);
}

void StratifiedScheduler::mark_nba_queued(size_t net_id) {
    size_t cid = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
    if (nba_queued_gen.size() <= cid) nba_queued_gen.resize(engine.netlist.size(), 0U);
    if (cid < nba_queued_gen.size()) nba_queued_gen[cid] = nba_gen;
}

void StratifiedScheduler::queue_nba(size_t net_id, const LogicVal& val, uint32_t offset, uint32_t slice_width, bool is_slice) {
    mark_nba_queued(net_id);
    nba_queue.push_back({net_id, val, offset, slice_width, is_slice});
}

void StratifiedScheduler::queue_nba_mem(const std::string& scoped_mem, int64_t addr, const LogicVal& val, uint32_t offset, uint32_t slice_width, bool is_slice) {
    nba_mem_queue.push_back({scoped_mem, addr, val, offset, slice_width, is_slice});
}

void StratifiedScheduler::queue_delayed_nba(uint64_t wake_time, size_t net_id, const LogicVal& val, uint32_t offset, uint32_t slice_width, bool is_slice) {
    delayed_nba_queue[wake_time].push_back({net_id, val, offset, slice_width, is_slice});
    time_wheel.schedule(wake_time, UINT32_MAX);
}

void StratifiedScheduler::queue_delayed_nba_mem(uint64_t wake_time, const std::string& scoped_mem, int64_t addr, const LogicVal& val, uint32_t offset, uint32_t slice_width, bool is_slice) {
    delayed_nba_mem_queue[wake_time].push_back({scoped_mem, addr, val, offset, slice_width, is_slice});
    time_wheel.schedule(wake_time, UINT32_MAX);
}

void StratifiedScheduler::queue_delayed_blocking(uint64_t wake_time, size_t pid, const std::string& target_name, const std::string& scope, const LogicVal& val) {
    delayed_blocking_queue[wake_time].push_back({pid, target_name, scope, val});
    time_wheel.schedule(wake_time, UINT32_MAX);
}

void StratifiedScheduler::queue_intra_event_nba(size_t trigger_net_id, EdgeType edge, size_t net_id, const LogicVal& val, uint32_t offset, uint32_t slice_width, bool is_slice) {
    intra_event_nba_queue.push_back({net_id, val, edge, trigger_net_id, current_sim_time, offset, slice_width, is_slice});
}

void StratifiedScheduler::queue_intra_event_blocking(size_t trigger_net_id, EdgeType edge, size_t pid, const std::string& target_name, const std::string& scope, const LogicVal& val) {
    intra_event_blocking_queue.push_back({pid, target_name, scope, val, edge, trigger_net_id, current_sim_time});
}

bool StratifiedScheduler::trigger_intra_event_nbas() {
    if (intra_event_nba_queue.empty()) return false;
    std::vector<IntraEventNbaItem> current_items;
    current_items.swap(intra_event_nba_queue);
    bool triggered_any = false;
    for (const auto& item : current_items) {
        if (item.reg_time >= current_sim_time) {
            intra_event_nba_queue.push_back(item);
            continue;
        }
        const auto& trig_net = engine.netlist[item.trigger_net_id];
        bool event_matched = false;
        if (item.edge == EdgeType::POSEDGE && trig_net.is_posedge()) event_matched = true;
        else if (item.edge == EdgeType::NEGEDGE && trig_net.is_negedge()) event_matched = true;
        else if (item.edge == EdgeType::LEVEL && trig_net.modified) event_matched = true;

        if (event_matched) {
            queue_nba(item.net_id, item.val, item.offset, item.slice_width, item.is_slice);
            triggered_any = true;
        } else {
            intra_event_nba_queue.push_back(item);
        }
    }
    return triggered_any;
}

bool StratifiedScheduler::trigger_intra_event_blocking() {
    if (intra_event_blocking_queue.empty()) return false;
    std::vector<IntraEventBlockingItem> current_items;
    current_items.swap(intra_event_blocking_queue);
    bool triggered_any = false;
    for (const auto& item : current_items) {
        if (item.reg_time >= current_sim_time) {
            intra_event_blocking_queue.push_back(item);
            continue;
        }
        const auto& trig_net = engine.netlist[item.trigger_net_id];
        bool event_matched = false;
        if (item.edge == EdgeType::POSEDGE && trig_net.is_posedge()) event_matched = true;
        else if (item.edge == EdgeType::NEGEDGE && trig_net.is_negedge()) event_matched = true;
        else if (item.edge == EdgeType::LEVEL && trig_net.modified) event_matched = true;

        if (event_matched) {
            size_t net_id = engine.get_net_id(item.scope, item.target_name);

            if (net_id != (size_t)-1) {
                if (!engine.netlist[net_id].has_procedural_assign) {
                    LogicVal old_v = engine.netlist[net_id].value;
                    LogicVal casted = (engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                        ? item.val
                        : LogicOps::cast_width(item.val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                    engine.netlist[net_id].set(casted);
                    if (engine.netlist[net_id].value != old_v) {
                        notify_net_changed(net_id);
                    }
                }
            }
            if (item.pid < engine.processes.size()) {
                engine.processes[item.pid].is_delayed = false;
            }
            step_process(item.pid);
            triggered_any = true;
        } else {
            intra_event_blocking_queue.push_back(item);
        }
    }
    return triggered_any;
}

void StratifiedScheduler::transfer_due_delayed_updates(uint64_t target_time) {
    if (delayed_nba_queue.empty() && delayed_nba_mem_queue.empty() && delayed_blocking_queue.empty() && pending_specify_events.empty()) return;
    // 1. Commit due delayed NBAs directly so they are immediately visible in this time slot
    auto it = delayed_nba_queue.find(target_time);
    if (it != delayed_nba_queue.end()) {
        for (const auto& item : it->second) {
            size_t target_id = (item.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[item.net_id] : item.net_id;
            if (!engine.netlist[target_id].has_procedural_assign) {
                LogicVal old_v = engine.netlist[target_id].value;
                if (item.is_slice) {
                    auto cur = old_v;
                    cur.deposit_slice(item.offset, item.slice_width, item.val);
                    engine.netlist[target_id].set(cur);
                } else {
                    engine.netlist[target_id].set(item.val);
                }
                if (target_id < native_nets_u64.size()) {
                    native_nets_u64[target_id] = engine.netlist[target_id].value.aval;
                }
                if (target_id < engine.alias_members.size()) {
                    for (size_t other_id : engine.alias_members[target_id]) {
                        if (other_id != target_id && other_id < engine.netlist.size()) {
                            engine.netlist[other_id].set(engine.netlist[target_id].value);
                            if (other_id < native_nets_u64.size()) native_nets_u64[other_id] = engine.netlist[target_id].value.aval;
                        }
                    }
                }
                if (engine.netlist[target_id].value != old_v) {
                    notify_net_changed(target_id);
                }
            }
            nba_commits_count++;
        }
        delayed_nba_queue.erase(it);
    }

    auto mit = delayed_nba_mem_queue.find(target_time);
    if (mit != delayed_nba_mem_queue.end()) {
        for (const auto& item : mit->second) {
            if (engine.memory_map.find(item.mem_scoped_name) != engine.memory_map.end()) {
                auto& mem = engine.memory_map.at(item.mem_scoped_name);
                mem.set_raw_word(item.addr, item.val);
            }
        }
        delayed_nba_mem_queue.erase(mit);
    }

    // 2. Commit due delayed blocking assignments and wake their processes
    auto bit = delayed_blocking_queue.find(target_time);
    if (bit != delayed_blocking_queue.end()) {
        for (const auto& b_item : bit->second) {
            size_t net_id = engine.get_net_id(b_item.scope, b_item.target_name);
            if (net_id != (size_t)-1) {
                if (!engine.netlist[net_id].has_procedural_assign) {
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
            }
            // Resume the waiting process
            if (b_item.pid < engine.processes.size()) {
                engine.processes[b_item.pid].is_delayed = false;
            }
            step_process(b_item.pid);
        }
        delayed_blocking_queue.erase(bit);
    }

    // 3. Commit due specify path events
    std::vector<size_t> committed_specify_nets;
    for (auto& kv : pending_specify_events) {
        if (kv.second.target_time <= target_time) {
            size_t nid = kv.second.net_id;
            engine.evaluator.write_slice({nid, 0, engine.netlist[nid].width}, kv.second.new_val);
            committed_specify_nets.push_back(kv.first);
        }
    }
    for (size_t nid : committed_specify_nets) {
        pending_specify_events.erase(nid);
    }
}

void StratifiedScheduler::invoke_task(BoundProcess& bp, TaskCallNode* tcall) {
    if (!tcall->task_name.empty() && tcall->task_name[0] == '$') {
        engine.evaluator.execute_statement(tcall, bp);
        if (!bp.call_stack.empty()) {
            bp.call_stack.back().pc++;
        } else {
            bp.pc++;
        }
        return;
    }

    std::string scoped_tname = bp.scope.empty() ? tcall->task_name : (bp.scope + "." + tcall->task_name);
    if (engine.dpi_import_map.find(scoped_tname) != engine.dpi_import_map.end() ||
        engine.dpi_import_map.find(tcall->task_name) != engine.dpi_import_map.end()) {
        engine.evaluator.execute_statement(tcall, bp);
        if (!bp.call_stack.empty()) {
            bp.call_stack.back().pc++;
        } else {
            bp.pc++;
        }
        return;
    }

    if (!tcall->class_type_name.empty()) {
        engine.evaluator.execute_statement(tcall, bp);
        if (!bp.call_stack.empty()) {
            bp.call_stack.back().pc++;
        } else {
            bp.pc++;
        }
        return;
    }

    TaskNode* target_task = nullptr;
    ClassObject* cl_obj = nullptr;
    auto dot = tcall->task_name.rfind('.');
    if (dot != std::string::npos) {
        std::string var_name = tcall->task_name.substr(0, dot);
        std::string method_name = tcall->task_name.substr(dot + 1);

        if (engine.is_semaphore(var_name, bp.scope) || engine.is_mailbox(var_name, bp.scope) ||
            method_name == "putc" || method_name == "len" || method_name == "toupper" ||
            method_name == "tolower" || method_name == "substr" || method_name == "getc" ||
            method_name == "atoi" || method_name == "atohex" || method_name == "atooct" ||
            method_name == "atobin" || method_name == "atoreal" || method_name == "compare" ||
            method_name == "icompare" || method_name == "push_back" || method_name == "push_front" ||
            method_name == "pop_back" || method_name == "pop_front" || method_name == "insert" ||
            method_name == "delete" || method_name == "reverse" || method_name == "sort" ||
            method_name == "rsort" || method_name == "shuffle") {
            engine.evaluator.execute_statement(tcall, bp);
            if (!bp.call_stack.empty()) {
                bp.call_stack.back().pc++;
            } else {
                bp.pc++;
            }
            return;
        }

        if (var_name == "this" || var_name == "super") {
            cl_obj = engine.evaluator.get_expr_eval().get_current_this();
        } else {
            if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                if (local && local->is_class_handle) {
                    cl_obj = engine.get_class_object(local->value.aval).get();
                }
            }
            if (!cl_obj && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_class_handle) {
                        cl_obj = engine.get_class_object(local->value.aval).get();
                        break;
                    }
                }
            }
            if (!cl_obj) {
                size_t nid = engine.get_net_id(bp.scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                    cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                }
            }
        }

        if (cl_obj && cl_obj->class_def) {
            target_task = cl_obj->class_def->dispatch_task(method_name);
            if (!target_task) {
                FunctionNode* fn = cl_obj->class_def->dispatch_function(method_name);
                if (fn) {
                    engine.evaluator.execute_statement(tcall, bp);
                    if (!bp.call_stack.empty()) {
                        bp.call_stack.back().pc++;
                    } else {
                        bp.pc++;
                    }
                    return;
                }
            }
        } else {
            std::string cls_name = "";
            if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
                LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(var_name);
                if (local && local->is_class_handle) cls_name = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
            }
            if (cls_name.empty()) {
                size_t nid = engine.get_net_id(bp.scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                    cls_name = engine.netlist[nid].type_name;
                }
            }
            if (cls_name.empty()) {
                cls_name = engine.get_class_type(var_name, bp.scope);
            }
            if (!cls_name.empty()) {
                const ClassNode* cls = engine.get_class_def(cls_name);
                if (cls) {
                    target_task = cls->dispatch_task(method_name);
                    if (!target_task) {
                        FunctionNode* fn = cls->dispatch_function(method_name);
                        if (fn) {
                            engine.evaluator.execute_statement(tcall, bp);
                            if (!bp.call_stack.empty()) bp.call_stack.back().pc++;
                            else bp.pc++;
                            return;
                        }
                    }
                }
            }
        }
    }

    if (!cl_obj) {
        if (!bp.call_stack.empty() && bp.call_stack.back().this_obj) {
            cl_obj = bp.call_stack.back().this_obj;
        } else if (engine.evaluator.get_expr_eval().get_current_this()) {
            cl_obj = engine.evaluator.get_expr_eval().get_current_this();
        }
    }

    if (!target_task) {
        if (tcall->task_name.rfind("$unit::", 0) == 0) {
            std::string uq = tcall->task_name.substr(7);
            size_t cu_id = 0;
            if (cl_obj && cl_obj->class_def) {
                cu_id = cl_obj->class_def->compilation_unit_id;
            } else if (engine.scope_cu_id.count(bp.scope)) {
                cu_id = engine.scope_cu_id.at(bp.scope);
            }
            std::string cu_prefix = "$unit_" + std::to_string(cu_id);
            if (engine.task_map.count(cu_prefix + "::" + uq)) {
                target_task = engine.task_map.at(cu_prefix + "::" + uq);
            }
        }
        if (!target_task) {
            for (const auto& kv : bp.active_explicit_imports) {
                if (kv.first == tcall->task_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.task_map.count(qname)) {
                        target_task = engine.task_map.at(qname);
                        break;
                    }
                }
            }
        }
        if (!target_task) {
            for (const auto& pkg : bp.active_wildcard_imports) {
                std::string qname = pkg + "::" + tcall->task_name;
                if (engine.task_map.count(qname)) {
                    target_task = engine.task_map.at(qname);
                    break;
                }
            }
        }
        if (!target_task) {
            if (engine.task_map.find(scoped_tname) != engine.task_map.end()) {
                target_task = engine.task_map.at(scoped_tname);
            } else {
                size_t cu_id = 0;
                if (cl_obj && cl_obj->class_def) {
                    cu_id = cl_obj->class_def->compilation_unit_id;
                } else if (engine.scope_cu_id.count(bp.scope)) {
                    cu_id = engine.scope_cu_id.at(bp.scope);
                }
                std::string cu_prefix = "$unit_" + std::to_string(cu_id);
                if (engine.task_map.count(cu_prefix + "::" + tcall->task_name)) {
                    target_task = engine.task_map.at(cu_prefix + "::" + tcall->task_name);
                } else if (tcall->task_name.find('.') == std::string::npos) {
                    std::string up_s = bp.scope;
                    while (up_s.find('.') != std::string::npos) {
                        up_s = up_s.substr(0, up_s.rfind('.'));
                        std::string up_tname = up_s + "." + tcall->task_name;
                        if (engine.task_map.count(up_tname)) {
                            target_task = engine.task_map.at(up_tname);
                            break;
                        }
                    }
                }
                if (!target_task && engine.task_map.find(tcall->task_name) != engine.task_map.end()) {
                    target_task = engine.task_map.at(tcall->task_name);
                }
            }
        }
        if (!target_task) {
            for (const auto& kv : bp.module_explicit_imports) {
                if (kv.first == tcall->task_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.task_map.count(qname)) {
                        target_task = engine.task_map.at(qname);
                        break;
                    }
                }
            }
            if (!target_task) {
                for (const auto& pkg : bp.module_wildcard_imports) {
                    std::string qname = pkg + "::" + tcall->task_name;
                    if (engine.task_map.count(qname)) {
                        target_task = engine.task_map.at(qname);
                        break;
                    }
                }
            }
        }
    }
    if (!target_task) {
        for (const auto& kv : bp.active_explicit_imports) {
            if (kv.first == tcall->task_name) {
                std::string qname = kv.second.first + "::" + kv.second.second;
                if (engine.function_map.count(qname)) {
                    engine.evaluator.execute_statement(tcall, bp);
                    if (!bp.call_stack.empty()) bp.call_stack.back().pc++;
                    else bp.pc++;
                    return;
                }
            }
        }
        for (const auto& pkg : bp.active_wildcard_imports) {
            std::string qname = pkg + "::" + tcall->task_name;
            if (engine.function_map.count(qname)) {
                engine.evaluator.execute_statement(tcall, bp);
                if (!bp.call_stack.empty()) bp.call_stack.back().pc++;
                else bp.pc++;
                return;
            }
        }
        if (engine.function_map.find(scoped_tname) != engine.function_map.end() ||
            engine.function_map.find(tcall->task_name) != engine.function_map.end()) {
            engine.evaluator.execute_statement(tcall, bp);
            if (!bp.call_stack.empty()) {
                bp.call_stack.back().pc++;
            } else {
                bp.pc++;
            }
            return;
        } else {
            for (const auto& kv : bp.module_explicit_imports) {
                if (kv.first == tcall->task_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        engine.evaluator.execute_statement(tcall, bp);
                        if (!bp.call_stack.empty()) bp.call_stack.back().pc++;
                        else bp.pc++;
                        return;
                    }
                }
            }
            for (const auto& pkg : bp.module_wildcard_imports) {
                std::string qname = pkg + "::" + tcall->task_name;
                if (engine.function_map.count(qname)) {
                    engine.evaluator.execute_statement(tcall, bp);
                    if (!bp.call_stack.empty()) bp.call_stack.back().pc++;
                    else bp.pc++;
                    return;
                }
            }
            if (!bp.call_stack.empty() && bp.call_stack.back().this_obj) {
                cl_obj = bp.call_stack.back().this_obj;
            } else if (engine.evaluator.get_expr_eval().get_current_this()) {
                cl_obj = engine.evaluator.get_expr_eval().get_current_this();
            }
            if (cl_obj && cl_obj->class_def) {
                target_task = cl_obj->class_def->dispatch_task(tcall->task_name);
                if (!target_task) {
                    FunctionNode* fn = cl_obj->class_def->dispatch_function(tcall->task_name);
                    if (fn) {
                        engine.evaluator.execute_statement(tcall, bp);
                        if (!bp.call_stack.empty()) {
                            bp.call_stack.back().pc++;
                        } else {
                            bp.pc++;
                        }
                        return;
                    }
                }
            }
        }
    }

    if (!target_task) {
        throw std::runtime_error("Unknown task called: " + tcall->task_name);
    }

    TaskActivationFrame frame(tcall->task_name, target_task, cl_obj);
    if (!target_task->is_automatic) {
        auto it = engine.static_task_frames.find(target_task);
        if (it != engine.static_task_frames.end()) {
            frame.local_frame = it->second;
        }
    }

    const size_t num_formals = target_task->ports.size();
    struct ArgBinding {
        ExpressionNode* actual_expr = nullptr;
        bool is_passed = false;
    };
    std::vector<ArgBinding> bindings(num_formals);

    for (size_t i = 0; i < tcall->args.size(); ++i) {
        bool is_named = (i < tcall->arg_names.size() && !tcall->arg_names[i].empty());
        if (!is_named) {
            if (i >= num_formals) {
                throw std::runtime_error("[CAS-DTINPCIL] Too many positional arguments in subroutine call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5");
            }
            bindings[i].is_passed = true;
            bindings[i].actual_expr = tcall->args[i].get();
        } else {
            const std::string& port_name = tcall->arg_names[i];
            int formal_idx = -1;
            for (size_t k = 0; k < num_formals; ++k) {
                if (target_task->ports[k].name == port_name) {
                    formal_idx = (int)k;
                    break;
                }
            }
            if (formal_idx == -1) {
                throw std::runtime_error("[CAS-DTINPCIL] Unrecognized formal argument name '" + port_name + "' in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.1");
            }
            if (bindings[formal_idx].is_passed) {
                throw std::runtime_error("[CAS-DTINPCIL] Duplicate binding for formal argument '" + port_name + "' in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.1");
            }
            bindings[formal_idx].is_passed = true;
            bindings[formal_idx].actual_expr = tcall->args[i].get();
        }
    }

    // 1. Formal port bindings & argument passing
    for (size_t i = 0; i < num_formals; ++i) {
        const auto& p = target_task->ports[i];
        uint32_t w = p.width > 0 ? p.width : ((p.type_name == "bit" || p.type_name == "logic" || p.type_name == "reg") ? 1 : (p.type_name == "byte" ? 8 : (p.type_name == "shortint" ? 16 : (p.type_name == "longint" ? 64 : 32))));
        if (p.msb_expr && p.lsb_expr) {
            auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
            auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
            if (msb_n && lsb_n) {
                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
            }
        }
        frame.local_frame.declare_var(p.name, w, p.is_signed, p.type_name, p.is_queue, p.is_dynamic_array, p.is_associative_array, p.assoc_key_type, p.assoc_key_width);
        LocalVar* callee_lv = frame.local_frame.get_var(p.name);
        if (callee_lv) {
            callee_lv->type_name = p.type_name;
            if (p.is_associative_array) {
                callee_lv->is_associative_array = true;
                bool is_2st = (p.type_name == "bit" || p.type_name == "int" || p.type_name == "byte" || p.type_name == "shortint" || p.type_name == "longint");
                callee_lv->assoc_array_data = AssociativeArrayObject(p.name, w, p.is_signed, p.assoc_key_type, p.assoc_key_width, is_2st);
            } else if (p.is_dynamic_array) {
                callee_lv->is_dynamic_array = true;
                callee_lv->dyn_array_data = DynamicArrayObject(p.name, w, p.is_signed);
            } else if (p.is_queue) {
                callee_lv->is_queue = true;
                callee_lv->queue_data = QueueObject(p.name, w, p.is_signed);
            } else if (!p.unpacked_dimensions.empty()) {
                callee_lv->is_unpacked_array = true;
                callee_lv->elem_width = w;
                for (const auto& udim : p.unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = engine.evaluator.eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                    if (udim.right_expr) b2 = engine.evaluator.eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                    else { b2 = b1 > 0 ? (b1 - 1) : 0; b1 = 0; }
                    ArrayDimInfo info;
                    info.left = b1; info.right = b2; info.is_unpacked = true;
                    callee_lv->dimensions.push_back(info);
                }
                callee_lv->unpacked_dims = (uint32_t)callee_lv->dimensions.size();
                uint32_t tot = 1;
                for (const auto& d : callee_lv->dimensions) {
                    if (d.is_unpacked) tot *= (uint32_t)d.size();
                }
                callee_lv->array_size = tot;
                callee_lv->arr_start_idx = callee_lv->dimensions.empty() ? 0 : std::min(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                callee_lv->arr_end_idx = callee_lv->dimensions.empty() ? 0 : std::max(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                callee_lv->unpacked_elements.assign(tot, LogicVal::make_x(callee_lv->elem_width));
            }
            if (p.is_virtual_interface) {
                callee_lv->is_virtual_interface = true;
                callee_lv->interface_name = p.interface_name;
                callee_lv->modport_name = p.modport_name;
            }
            if (p.is_class_handle || engine.is_class(p.type_name)) {
                callee_lv->is_class_handle = true;
                callee_lv->class_type_name = p.type_name;
            }
        }

        ExpressionNode* val_expr = nullptr;
        if (bindings[i].is_passed) {
            if (bindings[i].actual_expr != nullptr) {
                val_expr = bindings[i].actual_expr;
            } else {
                if (p.default_value) {
                    val_expr = p.default_value.get();
                } else {
                    throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + p.name + "' without default value in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.3");
                }
            }
        } else {
            if (p.default_value) {
                val_expr = p.default_value.get();
            } else {
                throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + p.name + "' without default value in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.3");
            }
        }

        if (p.direction == "input" || p.direction == "inout" || p.direction == "ref") {
            if (val_expr) {
                LocalVar* lv = frame.local_frame.get_var(p.name);
                if (lv && lv->is_associative_array) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                        AssociativeArrayObject* src_a = nullptr;
                        if (!bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(aid->name);
                                if (loc && loc->is_associative_array) { src_a = &loc->assoc_array_data; break; }
                            }
                        }
                        if (!src_a) src_a = engine.get_assoc_array(aid->name, bp.scope);
                        if (src_a) {
                            lv->assoc_array_data = *src_a;
                            lv->assoc_array_data.name = p.name;
                        }
                    }
                } else if (lv && lv->is_dynamic_array) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                        DynamicArrayObject* src_da = nullptr;
                        if (!bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(aid->name);
                                if (loc && loc->is_dynamic_array) { src_da = &loc->dyn_array_data; break; }
                            }
                        }
                        if (!src_da) src_da = engine.get_dynamic_array(aid->name, bp.scope);
                        if (src_da) {
                            lv->dyn_array_data = *src_da;
                            lv->dyn_array_data.name = p.name;
                        }
                    }
                } else if (lv && lv->is_queue) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                        QueueObject* src_q = nullptr;
                        if (!bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(aid->name);
                                if (loc && loc->is_queue) { src_q = &loc->queue_data; break; }
                            }
                        }
                        if (!src_q) src_q = engine.get_queue(aid->name, bp.scope);
                        if (src_q) {
                            lv->queue_data = *src_q;
                            lv->queue_data.name = p.name;
                        }
                    }
                } else if (lv && lv->is_unpacked_array) {
                    LogicVal arg_val = engine.evaluator.eval_expr(val_expr, bp.scope);
                    if (arg_val.is_unpacked) {
                        lv->unpacked_elements = arg_val.unpacked_elements;
                    } else {
                        auto elems = engine.evaluator.get_expr_eval().eval_array_expr(val_expr, bp.scope);
                        if (!elems.empty()) lv->unpacked_elements = elems;
                    }
                } else if (lv) {
                    LogicVal arg_val = engine.evaluator.eval_expr(val_expr, bp.scope);
                    if (p.type_name == "real" || p.type_name == "shortreal") {
                        lv->value = LogicVal::make_real(arg_val.to_real());
                    } else if (p.type_name == "string" || arg_val.is_string) {
                        lv->value = arg_val;
                    } else {
                        lv->value = LogicOps::cast_width(arg_val, w, p.is_signed);
                    }
                    if (p.type_name == "bit" || p.type_name == "int" || p.type_name == "byte" || p.type_name == "shortint" || p.type_name == "longint") {
                        lv->value.coerce_to_2state();
                    }
                    if (p.is_virtual_interface) {
                        lv->vif_handle = arg_val.aval;
                    }
                }
            }
        }

        if (p.direction == "output" || p.direction == "inout") {
            if (bindings[i].actual_expr) {
                if (auto id = dynamic_cast<IdentifierNode*>(bindings[i].actual_expr)) {
                    frame.output_bindings.push_back({p.name, id->name});
                }
            }
        }
    }

    // 2. Flatten task body statements
    for (auto& s : target_task->body) {
        flatten_task_statements(s.get(), frame.flattened_body);
    }

    // 3. Pre-declare task locals
    for (auto* s : frame.flattened_body) {
        if (auto vdecl = dynamic_cast<VarDeclStatementNode*>(s)) {
            if (!frame.local_frame.has_var(vdecl->var_name)) {
                bool is_cl = vdecl->is_class_handle || engine.is_class(vdecl->type_name);
                uint32_t eff_w = is_cl ? 64 : vdecl->width;
                if (!vdecl->packed_dimensions.empty()) {
                    uint32_t tot_w = 0;
                    for (const auto& pd : vdecl->packed_dimensions) {
                        if (pd.left_expr && pd.right_expr) {
                            LogicVal msb_v = engine.evaluator.eval_expr(pd.left_expr.get(), bp.scope);
                            LogicVal lsb_v = engine.evaluator.eval_expr(pd.right_expr.get(), bp.scope);
                            int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                            int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                            uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                            tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                        }
                    }
                    if (tot_w > 0) eff_w = tot_w;
                }
                frame.local_frame.declare_var(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name, vdecl->is_queue, vdecl->is_dynamic_array, vdecl->is_associative_array, vdecl->assoc_key_type, vdecl->assoc_key_width);
                LocalVar* callee_lv = frame.local_frame.get_var(vdecl->var_name);
                if (callee_lv) {
                    if (is_cl) {
                        callee_lv->is_class_handle = true;
                        callee_lv->class_type_name = !vdecl->class_type_name.empty() ? vdecl->class_type_name : vdecl->type_name;
                        callee_lv->width = 64;
                    }
                    if (vdecl->is_virtual_interface) {
                        callee_lv->is_virtual_interface = true;
                        callee_lv->interface_name = vdecl->interface_name;
                        callee_lv->modport_name = vdecl->modport_name;
                    }
                }
            }
        }
    }

    frame.pc = 0;
    bp.call_stack.push_back(std::move(frame));
}

void StratifiedScheduler::write_task_output(BoundProcess& bp, const std::string& actual_name, const LogicVal& val) {
    if (bp.call_stack.size() > 1) {
        auto& caller_frame = bp.call_stack[bp.call_stack.size() - 2];
        LocalVar* lv = caller_frame.local_frame.get_var(actual_name);
        if (lv) {
            if (lv->type_name == "real" || lv->type_name == "shortreal") {
                lv->value = LogicVal::make_real(val.to_real());
            } else if (lv->type_name == "string" || val.is_string) {
                lv->value = val;
            } else {
                lv->value = LogicOps::cast_width(val, lv->width, lv->is_signed);
            }
            if (lv->type_name == "bit" || lv->type_name == "int" || lv->type_name == "byte" || lv->type_name == "shortint" || lv->type_name == "longint") {
                lv->value.coerce_to_2state();
            }
            return;
        }
        if (caller_frame.this_obj && caller_frame.this_obj->has_property(actual_name)) {
            caller_frame.this_obj->set_property(actual_name, val);
            return;
        }
    }

    if (engine.evaluator.get_expr_eval().get_current_this() && engine.evaluator.get_expr_eval().get_current_this()->has_property(actual_name)) {
        engine.evaluator.get_expr_eval().get_current_this()->set_property(actual_name, val);
        return;
    }

    if (engine.evaluator.get_expr_eval().get_context().has_active_frame()) {
        LocalVar* local = engine.evaluator.get_expr_eval().get_context().lookup_local(actual_name);
        if (local) {
            if (local->type_name == "real" || local->type_name == "shortreal") {
                local->value = LogicVal::make_real(val.to_real());
            } else if (local->type_name == "string" || val.is_string) {
                local->value = val;
            } else {
                local->value = LogicOps::cast_width(val, local->width, local->is_signed);
            }
            if (local->type_name == "bit" || local->type_name == "int" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint") {
                local->value.coerce_to_2state();
            }
            return;
        }
    }

    std::string scoped_target = bp.scope.empty() ? actual_name : (bp.scope + "." + actual_name);
    size_t net_id = (size_t)-1;
    if (engine.net_map.find(scoped_target) != engine.net_map.end()) {
        net_id = engine.net_map.at(scoped_target);
    } else if (engine.net_map.find(actual_name) != engine.net_map.end()) {
        net_id = engine.net_map.at(actual_name);
    }

    if (net_id != (size_t)-1) {
        auto& net = engine.netlist[net_id];
        LogicVal casted;
        if (net.type_name == "real" || net.type_name == "shortreal") {
            casted = LogicVal::make_real(val.to_real());
        } else if (net.type_name == "string" || val.is_string) {
            casted = val;
        } else {
            casted = LogicOps::cast_width(val, net.width, net.is_signed);
        }
        if (net.type_name == "bit" || net.type_name == "byte" || net.type_name == "shortint" || net.type_name == "longint") {
            casted.coerce_to_2state();
        }
        if (net.value != casted) {
            net.set(casted);
            notify_net_changed(net_id);
        }
    }
}

void StratifiedScheduler::invoke_fork(size_t pid, ForkStatementNode* fork_stmt) {
    if (!fork_stmt) return;

    size_t total_children = fork_stmt->branches.size();
    if (total_children == 0) {
        return;
    }

    engine.processes[pid].fork_barrier.join_type = fork_stmt->join_type;
    engine.processes[pid].fork_barrier.total_children = total_children;
    engine.processes[pid].fork_barrier.completed_children = 0;
    engine.processes[pid].fork_barrier.child_pids.clear();
    engine.processes[pid].fork_barrier.in_fork_setup = true;

    if (fork_stmt->join_type == JoinType::JOIN_NONE) {
        engine.processes[pid].fork_barrier.active = false;
    } else {
        engine.processes[pid].fork_barrier.active = true;
    }

    if (!fork_stmt->block_name.empty()) {
        engine.processes[pid].named_blocks.push_back(fork_stmt->block_name);
    }

    // Spawn child processes
    for (auto& branch : fork_stmt->branches) {
        BoundProcess child_bp;
        child_bp.scope = engine.processes[pid].scope;
        child_bp.proc = engine.processes[pid].proc;
        child_bp.cached_time_unit_fs = engine.processes[pid].cached_time_unit_fs;
        child_bp.cached_delay_scale = engine.processes[pid].cached_delay_scale;
        child_bp.active_wildcard_imports = engine.processes[pid].active_wildcard_imports;
        child_bp.active_explicit_imports = engine.processes[pid].active_explicit_imports;
        child_bp.call_stack = engine.processes[pid].call_stack;
        child_bp.base_call_stack_depth = child_bp.call_stack.size();
        child_bp.named_blocks = engine.processes[pid].named_blocks;
        child_bp.parent_pid = pid;
        child_bp.pc = 0;
        child_bp.completed = false;
        child_bp.is_delayed = false;
        child_bp.is_reactive = engine.processes[pid].is_reactive;
        child_bp.is_program_process = engine.processes[pid].is_program_process;

        flatten_task_statements(branch.get(), child_bp.dynamic_statements);

        size_t child_pid = engine.processes.size();
        child_bp.pid = child_pid;
        engine.processes.push_back(std::move(child_bp));
        engine.processes[pid].fork_barrier.child_pids.push_back(child_pid);
        engine.processes[pid].active_children.push_back(child_pid);
    }

    // Step child processes in Active region
    std::vector<size_t> child_pids = engine.processes[pid].fork_barrier.child_pids;
    for (size_t c_pid : child_pids) {
        step_process(c_pid);
    }

    engine.processes[pid].fork_barrier.in_fork_setup = false;

    // Check if barrier was satisfied during synchronous execution
    if (engine.processes[pid].fork_barrier.active) {
        if (engine.processes[pid].fork_barrier.join_type == JoinType::JOIN &&
            engine.processes[pid].fork_barrier.completed_children >= engine.processes[pid].fork_barrier.total_children) {
            engine.processes[pid].fork_barrier.active = false;
        } else if (engine.processes[pid].fork_barrier.join_type == JoinType::JOIN_ANY &&
                   engine.processes[pid].fork_barrier.completed_children >= 1) {
            engine.processes[pid].fork_barrier.active = false;
        }
    }
}

bool StratifiedScheduler::has_active_descendants(size_t pid) {
    if (pid >= engine.processes.size()) return false;
    for (size_t c_pid : engine.processes[pid].active_children) {
        if (c_pid < engine.processes.size()) {
            if (!engine.processes[c_pid].completed) {
                return true;
            }
            if (has_active_descendants(c_pid)) {
                return true;
            }
        }
    }
    return false;
}

void StratifiedScheduler::terminate_process_tree(size_t target_pid) {
    if (target_pid >= engine.processes.size()) return;

    std::vector<size_t> children = engine.processes[target_pid].active_children;
    for (size_t c_pid : children) {
        terminate_process_tree(c_pid);
    }
    engine.processes[target_pid].active_children.clear();

    auto& p = engine.processes[target_pid];
    p.completed = true;
    p.is_delayed = false;
    p.wait_target.active = false;
    p.fork_barrier.active = false;
    p.is_waiting_fork = false;
    p.waiting_event_id = (size_t)-1;
    p.is_waiting_cycle = false;
    p.is_waiting_sync = false;
}

void StratifiedScheduler::trigger_named_event_id(size_t ev_id) {
    if (ev_id >= engine.named_events.size()) return;
    auto& ev = engine.named_events[ev_id];
    ev.last_triggered_time = current_sim_time;
    std::vector<size_t> pids_to_wake = std::move(ev.waiting_pids);
    ev.waiting_pids.clear();
    for (size_t w_pid : pids_to_wake) {
        if (w_pid < engine.processes.size() && !engine.processes[w_pid].completed) {
            engine.processes[w_pid].waiting_event_id = (size_t)-1;
            if (engine.processes[w_pid].is_reactive) {
                due_reactive_pids.push_back((uint32_t)w_pid);
            } else {
                bool already = false;
                for (uint32_t existing : pending_event_active_pids) {
                    if (existing == (uint32_t)w_pid) { already = true; break; }
                }
                if (!already) {
                    pending_event_active_pids.push_back((uint32_t)w_pid);
                }
            }
        }
    }
}

void StratifiedScheduler::trigger_named_event(const std::string& ev_name, const std::string& scope, bool is_nonblocking) {
    std::string scoped_name = scope.empty() ? ev_name : (scope + "." + ev_name);
    size_t ev_id = (size_t)-1;
    if (engine.named_event_map.find(scoped_name) != engine.named_event_map.end()) {
        ev_id = engine.named_event_map.at(scoped_name);
    } else if (engine.named_event_map.find(ev_name) != engine.named_event_map.end()) {
        ev_id = engine.named_event_map.at(ev_name);
    } else if (ev_name.find('[') != std::string::npos) {
        std::string base = ev_name.substr(0, ev_name.find('['));
        std::string scoped_base = scope.empty() ? base : (scope + "." + base);
        if (engine.named_event_map.count(scoped_base) || engine.named_event_map.count(base)) {
            ev_id = engine.named_events.size();
            engine.named_events.push_back({scoped_name, (uint64_t)-1, {}});
            engine.named_event_map[scoped_name] = ev_id;
            if (engine.named_event_map.find(ev_name) == engine.named_event_map.end()) {
                engine.named_event_map[ev_name] = ev_id;
            }
        }
    }

    if (ev_id == (size_t)-1) return;

    if (is_nonblocking) {
        nba_event_queue.push_back({ev_id});
    } else {
        trigger_named_event_id(ev_id);
    }
}

void StratifiedScheduler::disable_fork(size_t caller_pid) {
    if (caller_pid >= engine.processes.size()) return;

    std::vector<size_t> children = engine.processes[caller_pid].active_children;
    for (size_t c_pid : children) {
        terminate_process_tree(c_pid);
    }
    engine.processes[caller_pid].active_children.clear();
}

void StratifiedScheduler::notify_parent_child_completed(size_t child_pid) {
    if (child_pid >= engine.processes.size()) return;
    size_t ppid = engine.processes[child_pid].parent_pid;
    if (ppid == (size_t)-1 || ppid >= engine.processes.size()) return;

    auto& parent = engine.processes[ppid];

    // Remove child from direct parent's active_children
    auto& act = parent.active_children;
    act.erase(std::remove(act.begin(), act.end(), child_pid), act.end());

    // 1. Check fork barrier (fork ... join / join_any)
    if (parent.fork_barrier.active) {
        bool is_barrier_child = false;
        for (size_t b_cpid : parent.fork_barrier.child_pids) {
            if (b_cpid == child_pid) {
                is_barrier_child = true;
                break;
            }
        }
        if (is_barrier_child) {
            parent.fork_barrier.completed_children++;

            bool unblock = false;
            if (parent.fork_barrier.join_type == JoinType::JOIN) {
                if (parent.fork_barrier.completed_children >= parent.fork_barrier.total_children) {
                    unblock = true;
                }
            } else if (parent.fork_barrier.join_type == JoinType::JOIN_ANY) {
                if (parent.fork_barrier.completed_children >= 1) {
                    unblock = true;
                }
            }

            if (unblock) {
                parent.fork_barrier.active = false;
                if (!parent.fork_barrier.in_fork_setup) {
                    step_process(ppid);
                }
            }
        }
    }

    // 2. Check wait fork on ancestor chain (Â§9.6.3)
    size_t anc_pid = ppid;
    while (anc_pid != (size_t)-1 && anc_pid < engine.processes.size()) {
        auto& anc = engine.processes[anc_pid];
        if (anc.is_waiting_fork) {
            if (!has_active_descendants(anc_pid)) {
                anc.is_waiting_fork = false;
                step_process(anc_pid);
            }
        }
        anc_pid = anc.parent_pid;
    }
}
