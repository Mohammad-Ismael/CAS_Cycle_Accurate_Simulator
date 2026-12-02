#include "evaluator_internal.hpp"

bool Evaluator::exec_oop_and_container_stmt(StatementNode* stmt, BoundProcess& bp) {
    if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
        std::string ev_name = trig->event_name;
        for (const auto& idx : trig->index_exprs) {
            if (idx) {
                auto val = expr_eval.eval(idx.get(), bp.scope);
                if (val.is_string) {
                    ev_name += "[" + val.str_val + "]";
                } else {
                    ev_name += "[" + std::to_string(val.aval) + "]";
                }
            }
        }
        engine.scheduler.trigger_named_event(ev_name, bp.scope, trig->is_nonblocking);
        return true;
    }

    if (auto rstmt = dynamic_cast<RandomizeStatementNode*>(stmt)) {
        if (rstmt->call) {
            eval_expr(rstmt->call.get(), bp.scope);
        }
        return true;
    }

    if (auto tcall = dynamic_cast<TaskCallNode*>(stmt)) {
        if (tcall->task_name == "super.new") {
            ClassObject* cur_obj = expr_eval.get_current_this();
            const ClassNode* cur_cls = expr_eval.get_current_class_def();
            if (cur_obj && cur_cls) {
                const ClassNode* base_cls = cur_cls->base_class ? cur_cls->base_class : (!cur_cls->base_class_name.empty() ? engine.get_class_def(cur_cls->base_class_name) : nullptr);
                if (base_cls) {
                    FunctionNode* base_ctor = const_cast<ClassNode*>(base_cls)->get_constructor();
                    if (base_ctor) {
                        std::vector<LogicVal> arg_vals;
                        for (auto& a : tcall->args) arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                        LogicVal dummy;
                        expr_eval.eval_class_method(cur_obj, base_ctor, arg_vals, dummy);
                    }
                }
            }
            return true;
        }

        std::string tname = tcall->task_name;
        auto colons = tname.find("::");
        if (colons != std::string::npos && tcall->class_type_name.empty()) {
            tcall->class_type_name = tname.substr(0, colons);
            tcall->task_name = tname.substr(colons + 2);
        }

        if (!tcall->class_type_name.empty()) {
            const ClassNode* cls = engine.get_class_def(tcall->class_type_name);
            if (cls) {
                TaskNode* task_node = cls->get_task(tcall->task_name);
                FunctionNode* func_node = cls->get_function(tcall->task_name);
                if (func_node) {
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : tcall->args) arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                    LogicVal dummy;
                    expr_eval.eval_static_class_method(tcall->class_type_name, func_node, arg_vals, dummy, &tcall->args, bp.scope);
                    return true;
                }
                if (task_node) {
                    const ClassNode* prev_cd = expr_eval.get_current_class_def();
                    expr_eval.set_current_class_def(cls);
                    std::string frame_name = tcall->class_type_name + "::" + task_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    for (size_t i = 0; i < task_node->ports.size(); ++i) {
                        const auto& p = task_node->ports[i];
                        uint32_t w = 32;
                        if (p.msb_expr && p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(p.name, w, p.is_signed, p.type_name);
                        if (i < tcall->args.size()) {
                            LogicVal arg_v = eval_expr(tcall->args[i].get(), bp.scope);
                            expr_eval.get_context().set_local_value(p.name, arg_v);
                        } else if (p.default_value) {
                            LogicVal def_v = eval_expr(p.default_value.get(), bp.scope);
                            expr_eval.get_context().set_local_value(p.name, def_v);
                        }
                    }
                    std::string saved_scope = bp.scope;
                    bp.scope = tcall->class_type_name;

                    for (auto& s : task_node->get_body()) {
                        if (has_returned(bp)) break;
                        execute_statement(s.get(), bp);
                        if (has_returned(bp)) break;
                    }

                    bp.scope = saved_scope;
                    expr_eval.set_current_class_def(prev_cd);
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_class_def(prev_cd);
                    return true;
                }
            }
        }

        if (!tcall->task_name.empty() && tcall->task_name[0] == '$') return false;
        auto dot = tname.rfind('.');
        if (dot != std::string::npos) {
            std::string var_name = tname.substr(0, dot);
            std::string method = tname.substr(dot + 1);

            if (method == "putc") {
                LocalVar* local_target = nullptr;
                size_t net_target_id = (size_t)-1;
                LogicVal str_val;
                bool found_target = false;

                if (expr_eval.get_context().has_active_frame()) {
                    local_target = expr_eval.get_context().lookup_local(var_name);
                    if (local_target) {
                        str_val = local_target->value;
                        found_target = true;
                    }
                }
                if (!found_target && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* lv = it->local_frame.get_var(var_name);
                        if (lv) {
                            local_target = lv;
                            str_val = lv->value;
                            found_target = true;
                            break;
                        }
                    }
                }
                if (!found_target) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1) {
                        net_target_id = nid;
                        str_val = engine.netlist[nid].value;
                        found_target = true;
                    }
                }
                if (!found_target && expr_eval.get_current_this() && expr_eval.get_current_this()->has_property(var_name)) {
                    str_val = expr_eval.get_current_this()->get_property(var_name);
                    found_target = true;
                }
                if (found_target && tcall->args.size() >= 2) {
                    LogicVal iv = eval_expr(tcall->args[0].get(), bp.scope);
                    LogicVal cv = eval_expr(tcall->args[1].get(), bp.scope);
                    int idx = (int)iv.to_signed();
                    if (idx >= 0 && idx < (int)str_val.str_val.size()) {
                        str_val.str_val[idx] = (char)(cv.aval & 0xFF);
                        if (local_target) {
                            local_target->value = str_val;
                        } else if (net_target_id != (size_t)-1) {
                            engine.netlist[net_target_id].set(str_val);
                        } else if (expr_eval.get_current_this()) {
                            expr_eval.get_current_this()->set_property(var_name, str_val);
                        }
                    }
                }
                return true;
            }
            if (method == "delete") {
                DynamicArrayObject* da = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_dynamic_array) da = &local->dyn_array_data;
                }
                if (!da && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                    }
                }
                if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(var_name)) {
                    da = expr_eval.get_current_this()->get_dynamic_array(var_name);
                }
                if (!da) da = engine.get_dynamic_array(var_name, bp.scope);
                if (da) {
                    da->delete_all();
                    return true;
                }

                QueueObject* q = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_queue) q = &local->queue_data;
                }
                if (!q && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_queue) { q = &local->queue_data; break; }
                    }
                }
                if (!q) q = engine.get_queue(var_name, bp.scope);
                if (q) {
                    if (tcall->args.empty()) {
                        q->delete_all();
                    } else {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->delete_at(idx);
                        }
                    }
                    return true;
                }

                AssociativeArrayObject* assoc = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_associative_array) assoc = &local->assoc_array_data;
                }
                if (!assoc && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                    }
                }
                if (!assoc) assoc = engine.get_assoc_array(var_name, bp.scope);
                if (assoc) {
                    if (tcall->args.empty()) {
                        assoc->delete_all();
                    } else {
                        LogicVal k = eval_expr(tcall->args[0].get(), bp.scope);
                        if (assoc->is_string_key) {
                            assoc->delete_key(k.str_val);
                        } else {
                            uint64_t key = k.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                key &= ((1ULL << assoc->key_width) - 1);
                            }
                            assoc->delete_key(key);
                        }
                    }
                    return true;
                }
            }

            if (method == "len" || method == "getc" || method == "toupper" || method == "tolower" ||
                method == "compare" || method == "icompare" || method == "substr" || method == "atoi" ||
                method == "atohex" || method == "atooct" || method == "atobin" || method == "atoreal") {
                return true;
            }

            if (engine.is_semaphore(var_name, bp.scope)) {
                uint64_t handle_id = engine.get_semaphore_handle_id(var_name, bp.scope, &bp, &expr_eval.get_context());
                auto sobj = engine.get_semaphore(handle_id);
                if (sobj) {
                    int count = 1;
                    if (!tcall->args.empty()) {
                        LogicVal kval = expr_eval.eval(tcall->args[0].get(), bp.scope);
                        count = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    if (method == "get") {
                        if (sobj->keys >= count && sobj->waiting_threads.empty()) {
                            sobj->keys -= count;
                        } else {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.keys_requested = count;
                            sobj->waiting_threads.push_back(wt);
                        }
                        return true;
                    }
                    if (method == "put") {
                        sobj->keys += count;
                        while (!sobj->waiting_threads.empty()) {
                            auto front = sobj->waiting_threads.front();
                            if (sobj->keys >= front.keys_requested) {
                                sobj->keys -= front.keys_requested;
                                sobj->waiting_threads.pop_front();
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            } else {
                                break;
                            }
                        }
                        return true;
                    }
                    if (method == "try_get") {
                        if (sobj->keys >= count) {
                            sobj->keys -= count;
                        }
                        return true;
                    }
                }
                return true;
            }

            if (engine.is_mailbox(var_name, bp.scope)) {
                uint64_t handle_id = engine.get_mailbox_handle_id(var_name, bp.scope, &bp, &expr_eval.get_context());
                auto mobj = engine.get_mailbox(handle_id);
                if (mobj) {
                    if (method == "put") {
                        LogicVal msg = expr_eval.eval(tcall->args[0].get(), bp.scope);
                        if (mobj->bound > 0 && mobj->queue.size() >= (size_t)mobj->bound) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.val_to_put = msg;
                            wt.is_put = true;
                            mobj->waiting_put_threads.push_back(wt);
                        } else {
                            if (!mobj->waiting_get_threads.empty()) {
                                auto front = mobj->waiting_get_threads.front();
                                mobj->waiting_get_threads.pop_front();
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    write_variable(front.dest_var_name, msg, wake_bp);
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            } else {
                                mobj->queue.push_back(msg);
                            }
                        }
                        return true;
                    }
                    if (method == "get") {
                        std::string dest_var = "";
                        if (!tcall->args.empty()) {
                            if (auto id_node = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                                dest_var = id_node->name;
                            }
                        }
                        if (mobj->queue.empty()) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.dest_var_name = dest_var;
                            wt.is_put = false;
                            mobj->waiting_get_threads.push_back(wt);
                        } else {
                            LogicVal msg = mobj->queue.front();
                            mobj->queue.pop_front();
                            if (!dest_var.empty()) {
                                write_variable(dest_var, msg, bp);
                            }
                            if (!mobj->waiting_put_threads.empty()) {
                                auto front = mobj->waiting_put_threads.front();
                                mobj->waiting_put_threads.pop_front();
                                mobj->queue.push_back(front.val_to_put);
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            }
                        }
                        return true;
                    }
                    if (method == "peek") {
                        std::string dest_var = "";
                        if (!tcall->args.empty()) {
                            if (auto id_node = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                                dest_var = id_node->name;
                            }
                        }
                        if (mobj->queue.empty()) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.dest_var_name = dest_var;
                            wt.is_put = false;
                            mobj->waiting_get_threads.push_back(wt);
                        } else {
                            LogicVal msg = mobj->queue.front();
                            if (!dest_var.empty()) {
                                write_variable(dest_var, msg, bp);
                            }
                        }
                        return true;
                    }
                }
                return true;
            }

            ClassObject* cl_obj = nullptr;
            if (var_name == "this" || var_name == "super") {
                cl_obj = expr_eval.get_current_this();
            } else {
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                        local->is_class_handle = true;
                        local->class_type_name = local->type_name;
                        cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                }
                if (!cl_obj && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                            local->is_class_handle = true;
                            local->class_type_name = local->type_name;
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
                if (!cl_obj && var_name.find('.') != std::string::npos) {
                    size_t last_dot = var_name.rfind('.');
                    std::string base_path = var_name.substr(0, last_dot);
                    std::string prop = var_name.substr(last_dot + 1);
                    MemberAccessNode sub_man(base_path, prop);
                    LogicVal handle_val = expr_eval.eval(&sub_man, bp.scope);
                    if (!handle_val.is_unknown() && handle_val.aval != 0) {
                        cl_obj = engine.get_class_object(handle_val.aval).get();
                    }
                }
            }
            CovergroupInstance* cg_inst = nullptr;
            if (!cl_obj) {
                uint64_t handle_id = 0;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_covergroup_handle) {
                        handle_id = local->value.aval;
                    }
                }
                if (handle_id == 0 && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_covergroup_handle) {
                            handle_id = local->value.aval;
                            break;
                        }
                    }
                }
                if (handle_id == 0) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                        handle_id = engine.netlist[nid].value.aval;
                    }
                }
                if (handle_id != 0) {
                    cg_inst = engine.get_covergroup_instance(handle_id).get();
                }
            }
            if (cg_inst) {
                if (method == "sample") {
                    cg_inst->sample([&](ExpressionNode* e, const std::string& sc) {
                        return expr_eval.eval(e, sc.empty() ? bp.scope : sc);
                    });
                    return true;
                }
            }
            std::string static_type = "";
            if (cl_obj && var_name == "this") static_type = cl_obj->class_type_name;
            else {
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_class_handle) static_type = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
                }
                if (static_type.empty() && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_class_handle) { static_type = !local->class_type_name.empty() ? local->class_type_name : local->type_name; break; }
                    }
                }
                if (static_type.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                        static_type = engine.get_class_type(var_name, bp.scope);
                    }
                }
                if (static_type.empty()) {
                    static_type = engine.get_class_type(var_name, bp.scope);
                }
            }
            const ClassNode* static_def = !static_type.empty() ? engine.get_class_def(static_type) : (cl_obj ? cl_obj->class_def : nullptr);

            if (cl_obj) {
                if (method == "srandom") {
                    uint32_t seed = 0;
                    if (!tcall->args.empty()) {
                        seed = static_cast<uint32_t>(expr_eval.eval(tcall->args[0].get(), bp.scope).aval);
                    }
                    cl_obj->srandom(seed);
                    return true;
                }
                if (method == "randomize") {
                    std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                    engine.solver.solve(cl_obj, dummy_inline, bp.scope, [&](ExpressionNode* e) {
                        return expr_eval.eval(e, bp.scope);
                    });
                    return true;
                }
                if (var_name == "super" && method == "new") {
                    const ClassNode* cur_class = expr_eval.get_current_class_def();
                    if (!cur_class) cur_class = cl_obj->class_def;
                    FunctionNode* base_ctor = (cur_class && cur_class->base_class) ?
                                              cur_class->base_class->get_constructor() : nullptr;
                    if (base_ctor) {
                        std::vector<LogicVal> arg_vals;
                        for (auto& a : tcall->args) {
                            arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                        }
                        LogicVal dummy;
                        expr_eval.eval_class_method(cl_obj, base_ctor, arg_vals, dummy);
                    }
                    return true;
                }
            }

            if (cl_obj || static_def) {
                TaskNode* task_node = nullptr;
                FunctionNode* func_node = nullptr;
                if (var_name == "super") {
                    const ClassNode* cur_class = expr_eval.get_current_class_def();
                    if (!cur_class && cl_obj) cur_class = cl_obj->class_def;
                    if (cur_class && cur_class->base_class) {
                        task_node = cur_class->base_class->find_task(method);
                        if (!task_node) func_node = cur_class->base_class->find_function(method);
                    }
                } else {
                    bool is_virt = false;
                    if (static_def) is_virt = static_def->is_method_virtual(method);
                    else if (cl_obj && cl_obj->class_def) is_virt = cl_obj->class_def->is_method_virtual(method);

                    if (is_virt && cl_obj && cl_obj->class_def) {
                        task_node = cl_obj->class_def->dispatch_task(method);
                        if (!task_node) func_node = cl_obj->class_def->dispatch_function(method);
                    } else if (static_def) {
                        task_node = static_def->find_task(method);
                        if (!task_node) func_node = static_def->find_function(method);
                    } else if (cl_obj && cl_obj->class_def) {
                        task_node = cl_obj->class_def->find_task(method);
                        if (!task_node) func_node = cl_obj->class_def->find_function(method);
                    }
                }

                if (task_node) {
                    ClassObject* prev_this = expr_eval.get_current_this();
                    expr_eval.set_current_this(cl_obj);
                    std::vector<LogicVal> evaluated_args;
                    size_t n_ports = task_node->ports.size();
                    size_t max_args = std::max(n_ports, tcall->args.size());
                    for (size_t i = 0; i < max_args; ++i) {
                        if (i < tcall->args.size() && tcall->args[i]) {
                            evaluated_args.push_back(eval_expr(tcall->args[i].get(), bp.scope));
                        } else if (i < n_ports && task_node->ports[i].default_value) {
                            evaluated_args.push_back(eval_expr(task_node->ports[i].default_value.get(), bp.scope));
                        } else {
                            evaluated_args.push_back(LogicVal::make_x(i < n_ports && task_node->ports[i].width > 0 ? task_node->ports[i].width : 32));
                        }
                    }
                    std::string class_type = cl_obj ? cl_obj->class_type_name : static_type;
                    std::string frame_name = class_type + "::" + task_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    std::vector<std::pair<std::string, std::string>> output_bindings;
                    for (size_t i = 0; i < task_node->ports.size(); ++i) {
                        const auto& p = task_node->ports[i];
                        uint32_t w = 32;
                        if (p.msb_expr && p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(p.name, w, p.is_signed, p.type_name);
                        if (p.type_name == "string") {
                            LocalVar* lv = expr_eval.get_context().lookup_local(p.name);
                            if (lv) lv->value = LogicVal::make_string("");
                        }
                        if (i < evaluated_args.size()) {
                            expr_eval.get_context().set_local_value(p.name, evaluated_args[i]);
                        }
                        if (p.direction == "output" || p.direction == "inout") {
                            if (i < tcall->args.size() && tcall->args[i]) {
                                if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[i].get())) {
                                    output_bindings.push_back({p.name, id->name});
                                }
                            }
                        }
                    }
                    const ClassNode* prev_cd_m = expr_eval.get_current_class_def();
                    expr_eval.set_current_class_def(cl_obj ? cl_obj->class_def : static_def);
                    std::string saved_scope = bp.scope;
                    if (bp.scope.empty()) bp.scope = class_type;

                    for (auto& s : task_node->get_body()) {
                        if (has_returned(bp)) break;
                        execute_statement(s.get(), bp);
                        if (has_returned(bp)) break;
                    }

                    bp.scope = saved_scope;
                    expr_eval.set_current_class_def(prev_cd_m);
                    std::vector<std::pair<std::string, LogicVal>> output_vals;
                    for (const auto& binding : output_bindings) {
                        LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(binding.first) : nullptr;
                        if (lv) {
                            output_vals.push_back({binding.second, lv->value});
                        }
                    }
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_this(prev_this);
                    for (const auto& out : output_vals) {
                        write_variable(out.first, out.second, bp);
                    }
                    return true;
                }
                if (func_node) {
                    ClassObject* prev_this = expr_eval.get_current_this();
                    expr_eval.set_current_this(cl_obj);
                    std::vector<LogicVal> evaluated_args;
                    size_t n_inputs = func_node->inputs.size();
                    size_t max_args = std::max(n_inputs, tcall->args.size());
                    for (size_t i = 0; i < max_args; ++i) {
                        if (i < tcall->args.size() && tcall->args[i]) {
                            evaluated_args.push_back(eval_expr(tcall->args[i].get(), bp.scope));
                        } else if (i < n_inputs && func_node->inputs[i].default_value) {
                            evaluated_args.push_back(eval_expr(func_node->inputs[i].default_value.get(), bp.scope));
                        } else {
                            evaluated_args.push_back(LogicVal::make_x(i < n_inputs && func_node->inputs[i].width > 0 ? func_node->inputs[i].width : 32));
                        }
                    }
                    std::string class_type = cl_obj ? cl_obj->class_type_name : static_type;
                    std::string frame_name = class_type + "::" + func_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    if (expr_eval.get_context().current_frame()) {
                        expr_eval.get_context().current_frame()->func_return_name = func_node->name;
                    }
                    expr_eval.get_context().declare_local(func_node->name, func_node->return_width, func_node->return_signed, func_node->return_type_name);

                    std::vector<std::pair<std::string, std::string>> output_bindings;
                    for (size_t i = 0; i < func_node->inputs.size(); ++i) {
                        const auto& in_p = func_node->inputs[i];
                        uint32_t w = 32;
                        if (in_p.msb_expr && in_p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(in_p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(in_p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(in_p.name, w, in_p.is_signed, in_p.type_name);
                        if (in_p.type_name == "string") {
                            LocalVar* lv = expr_eval.get_context().lookup_local(in_p.name);
                            if (lv) lv->value = LogicVal::make_string("");
                        }
                        if (i < evaluated_args.size()) {
                            expr_eval.get_context().set_local_value(in_p.name, evaluated_args[i]);
                        }
                        if (in_p.direction == "output" || in_p.direction == "inout") {
                            if (i < tcall->args.size() && tcall->args[i]) {
                                if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[i].get())) {
                                    output_bindings.push_back({in_p.name, id->name});
                                }
                            }
                        }
                    }

                    BoundProcess* prev_bp = expr_eval.get_current_process();
                    BoundProcess call_bp{frame_name, nullptr, 0, false};
                    call_bp.scope = !bp.scope.empty() ? bp.scope : class_type;
                    expr_eval.set_current_process(&call_bp);
                    for (auto& s : func_node->get_body()) {
                        if (has_returned(call_bp)) break;
                        execute_statement(s.get(), call_bp);
                        if (has_returned(call_bp)) break;
                    }
                    expr_eval.set_current_process(prev_bp);

                    std::vector<std::pair<std::string, LogicVal>> output_vals;
                    for (const auto& binding : output_bindings) {
                        LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(binding.first) : nullptr;
                        if (lv) {
                            output_vals.push_back({binding.second, lv->value});
                        }
                    }
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_this(prev_this);

                    for (const auto& out : output_vals) {
                        write_variable(out.first, out.second, bp);
                    }
                    return true;
                }
            }
            QueueObject* q = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) {
                        q = &local->queue_data;
                        break;
                    }
                }
            }
            if (!q) {
                q = engine.get_queue(var_name, bp.scope);
            }
            if (!q && var_name.find('.') != std::string::npos) {
                size_t sdot = var_name.rfind('.');
                std::string obj_n = var_name.substr(0, sdot);
                std::string prop_n = var_name.substr(sdot + 1);
                ClassObject* cl_obj = nullptr;
                if (obj_n == "this" || obj_n == "super") {
                    cl_obj = expr_eval.get_current_this();
                } else {
                    if (expr_eval.get_context().has_active_frame()) {
                        LocalVar* local = expr_eval.get_context().lookup_local(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(obj_n);
                            if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(bp.scope, obj_n);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                            cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                }
                if (cl_obj) {
                    if (!cl_obj->has_queue(prop_n) && cl_obj->class_def) {
                        if (const auto* mv = cl_obj->class_def->find_member_var(prop_n)) {
                            if (mv->is_queue) {
                                cl_obj->queues[prop_n] = QueueObject(prop_n, mv->width, mv->is_signed);
                            }
                        }
                    }
                    q = cl_obj->get_queue(prop_n);
                }
            }
            if (q) {
                if (method == "push_back") {
                    if (!tcall->args.empty()) {
                        LogicVal val = eval_expr(tcall->args[0].get(), bp.scope);
                        q->push_back(val);
                    }
                    return true;
                } else if (method == "push_front") {
                    if (!tcall->args.empty()) {
                        LogicVal val = eval_expr(tcall->args[0].get(), bp.scope);
                        q->push_front(val);
                    }
                    return true;
                } else if (method == "pop_front") {
                    q->pop_front();
                    return true;
                } else if (method == "pop_back") {
                    q->pop_back();
                    return true;
                } else if (method == "insert") {
                    if (tcall->args.size() >= 2) {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        LogicVal item_v = eval_expr(tcall->args[1].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->insert(idx, item_v);
                        }
                    }
                    return true;
                } else if (method == "delete") {
                    if (tcall->args.empty()) {
                        q->delete_all();
                    } else {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->delete_at(idx);
                        }
                    }
                    return true;
                } else if (method == "reverse") {
                    std::reverse(q->elements.begin(), q->elements.end());
                    return true;
                } else if (method == "sort" || method == "rsort") {
                    std::string iter_name = "item";
                    if (!tcall->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                            iter_name = id->name;
                        }
                    }
                    auto eval_elem_key = [&](const LogicVal& elem, size_t idx) -> LogicVal {
                        if (!tcall->with_expr) return elem;
                        expr_eval.get_context().push_frame("with_frame");
                        expr_eval.get_context().declare_local(iter_name, elem.width, elem.is_signed);
                        expr_eval.get_context().set_local_value(iter_name, elem);
                        expr_eval.get_context().declare_local(iter_name + ".index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local(iter_name + "_index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local("index", 32, false);
                        expr_eval.get_context().set_local_value("index", LogicVal::make_known(32, (uint64_t)idx));
                        LogicVal key = expr_eval.eval(tcall->with_expr.get(), bp.scope);
                        expr_eval.get_context().pop_frame();
                        return key;
                    };
                    std::vector<std::pair<LogicVal, size_t>> tagged(q->elements.size());
                    for (size_t i = 0; i < q->elements.size(); ++i) {
                        tagged[i] = {eval_elem_key(q->elements[i], i), i};
                    }
                    std::stable_sort(tagged.begin(), tagged.end(), [&](const auto& a, const auto& b) {
                        bool less = false;
                        if (a.first.is_string && b.first.is_string) less = (a.first.str_val < b.first.str_val);
                        else if (a.first.is_signed && b.first.is_signed) less = ((int64_t)a.first.to_signed() < (int64_t)b.first.to_signed());
                        else less = (a.first.aval < b.first.aval);
                        return (method == "rsort") ? (!less && !(a.first == b.first)) : less;
                    });
                    std::deque<LogicVal> sorted_elems(q->elements.size());
                    for (size_t i = 0; i < q->elements.size(); ++i) {
                        sorted_elems[i] = q->elements[tagged[i].second];
                    }
                    q->elements = std::move(sorted_elems);
                    return true;
                }
            }
            DynamicArrayObject* da = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) {
                        da = &local->dyn_array_data;
                        break;
                    }
                }
            }
            if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(var_name)) {
                da = expr_eval.get_current_this()->get_dynamic_array(var_name);
            }
            if (!da) {
                da = engine.get_dynamic_array(var_name, bp.scope);
            }
            if (da) {
                if (method == "delete") {
                    da->delete_all();
                    return true;
                } else if (method == "reverse") {
                    std::reverse(da->elements.begin(), da->elements.end());
                    return true;
                } else if (method == "sort" || method == "rsort") {
                    std::string iter_name = "item";
                    if (!tcall->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                            iter_name = id->name;
                        }
                    }
                    auto eval_elem_key = [&](const LogicVal& elem, size_t idx) -> LogicVal {
                        if (!tcall->with_expr) return elem;
                        expr_eval.get_context().push_frame("with_frame");
                        expr_eval.get_context().declare_local(iter_name, elem.width, elem.is_signed);
                        expr_eval.get_context().set_local_value(iter_name, elem);
                        expr_eval.get_context().declare_local(iter_name + ".index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local(iter_name + "_index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local("index", 32, false);
                        expr_eval.get_context().set_local_value("index", LogicVal::make_known(32, (uint64_t)idx));
                        LogicVal key = expr_eval.eval(tcall->with_expr.get(), bp.scope);
                        expr_eval.get_context().pop_frame();
                        return key;
                    };
                    std::vector<std::pair<LogicVal, size_t>> tagged(da->elements.size());
                    for (size_t i = 0; i < da->elements.size(); ++i) {
                        tagged[i] = {eval_elem_key(da->elements[i], i), i};
                    }
                    std::stable_sort(tagged.begin(), tagged.end(), [&](const auto& a, const auto& b) {
                        bool less = false;
                        if (a.first.is_string && b.first.is_string) less = (a.first.str_val < b.first.str_val);
                        else if (a.first.is_signed && b.first.is_signed) less = ((int64_t)a.first.to_signed() < (int64_t)b.first.to_signed());
                        else less = (a.first.aval < b.first.aval);
                        return (method == "rsort") ? (!less && !(a.first == b.first)) : less;
                    });
                    std::vector<LogicVal> sorted_elems(da->elements.size());
                    for (size_t i = 0; i < da->elements.size(); ++i) {
                        sorted_elems[i] = da->elements[tagged[i].second];
                    }
                    da->elements = std::move(sorted_elems);
                    return true;
                }
            }
            AssociativeArrayObject* assoc = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) {
                        assoc = &local->assoc_array_data;
                        break;
                    }
                }
            }
            if (!assoc) {
                assoc = engine.get_assoc_array(var_name, bp.scope);
            }
            if (assoc) {
                auto write_tcall_arg = [&](ExpressionNode* arg_expr, const LogicVal& val) {
                    if (auto id = dynamic_cast<IdentifierNode*>(arg_expr)) {
                        bool written = false;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* lv = expr_eval.get_context().lookup_local(id->name);
                            if (lv) {
                                lv->value = val.is_string ? val : LogicOps::cast_width(val, lv->width, lv->is_signed);
                                written = true;
                            }
                        }
                        if (!written && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* lv = it->local_frame.get_var(id->name);
                                if (lv) {
                                    lv->value = val.is_string ? val : LogicOps::cast_width(val, lv->width, lv->is_signed);
                                    written = true;
                                    break;
                                }
                            }
                        }
                        if (!written) {
                            size_t net_id = engine.get_net_id(bp.scope, id->name);
                            if (net_id != (size_t)-1) {
                                LogicVal casted = (val.is_string || engine.netlist[net_id].type_name == "string")
                                    ? val : LogicOps::cast_width(val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                engine.netlist[net_id].set(casted);
                            }
                        }
                    }
                };

                if (method == "delete") {
                    if (tcall->args.empty()) {
                        assoc->delete_all();
                    } else {
                        LogicVal k = eval_expr(tcall->args[0].get(), bp.scope);
                        if (assoc->is_string_key) {
                            assoc->delete_key(k.str_val);
                        } else {
                            uint64_t key = k.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                key &= ((1ULL << assoc->key_width) - 1);
                            }
                            assoc->delete_key(key);
                        }
                    }
                    return true;
                } else if (method == "first" || method == "last") {
                    if (assoc->is_string_key) {
                        std::string out_k;
                        bool ok = (method == "first") ? assoc->first(out_k) : assoc->last(out_k);
                        if (ok && !tcall->args.empty()) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = out_k;
                            write_tcall_arg(tcall->args[0].get(), sv);
                        }
                    } else {
                        uint64_t out_k = 0;
                        bool ok = (method == "first") ? assoc->first(out_k) : assoc->last(out_k);
                        if (ok && !tcall->args.empty()) {
                            write_tcall_arg(tcall->args[0].get(), LogicVal(64, out_k, 0));
                        }
                    }
                    return true;
                } else if (method == "next" || method == "prev") {
                    if (assoc->is_string_key) {
                        std::string in_out_k;
                        if (!tcall->args.empty()) {
                            LogicVal k_val = eval_expr(tcall->args[0].get(), bp.scope);
                            in_out_k = k_val.str_val;
                        }
                        bool ok = (method == "next") ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                        if (ok && !tcall->args.empty()) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = in_out_k;
                            write_tcall_arg(tcall->args[0].get(), sv);
                        }
                    } else {
                        uint64_t in_out_k = 0;
                        if (!tcall->args.empty()) {
                            LogicVal k_val = eval_expr(tcall->args[0].get(), bp.scope);
                            in_out_k = k_val.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                in_out_k &= ((1ULL << assoc->key_width) - 1);
                            }
                        }
                        bool ok = (method == "next") ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                        if (ok && !tcall->args.empty()) {
                            write_tcall_arg(tcall->args[0].get(), LogicVal(64, in_out_k, 0));
                        }
                    }
                    return true;
                }
            }
        }

        return false;
    }
    return false;
}
