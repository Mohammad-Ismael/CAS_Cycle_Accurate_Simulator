#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::eval_method_or_call(ExpressionNode* expr, const std::string& scope, bool& handled) {
    handled = true;
    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        if (smc->method_name == "create") {
            std::string target_cls = smc->class_type_name;
            auto pos = target_cls.rfind("::type_id");
            if (pos != std::string::npos) {
                target_cls = target_cls.substr(0, pos);
            }
            if (!target_cls.empty()) {
                auto obj = engine.allocate_class_object(target_cls);
                FunctionNode* ctor = obj->class_def ? obj->class_def->get_constructor() : nullptr;
                if (ctor) {
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : smc->args) arg_vals.push_back(eval(a.get(), scope));
                    LogicVal dummy;
                    eval_class_method(obj.get(), ctor, arg_vals, dummy);
                }
                return LogicVal(64, obj->handle_id, 0);
            }
        }

        std::string full_fn = smc->class_type_name + "::" + smc->method_name;
        if (engine.function_map.find(full_fn) != engine.function_map.end() ||
            engine.function_map.find(smc->method_name) != engine.function_map.end()) {
            std::vector<LogicVal> evaluated_args;
            for (auto& a : smc->args) evaluated_args.push_back(eval(a.get(), scope));
            LogicVal ret(32, 0, 0);
            if (eval_function(full_fn, evaluated_args, ret)) return ret;
            if (eval_function(smc->method_name, evaluated_args, ret)) return ret;
        }

        const ClassNode* cls_def = engine.get_class_def(smc->class_type_name);
        if (cls_def) {
            FunctionNode* fn = cls_def->get_function(smc->method_name);
            if (fn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : smc->args) arg_vals.push_back(eval(a.get(), scope));
                LogicVal res;
                eval_static_class_method(smc->class_type_name, fn, arg_vals, res, &smc->args, scope);
                return res;
            }
        }
        return LogicVal::make_known(32, 0);
    }

    if (auto rcall = dynamic_cast<RandomizeCallNode*>(expr)) {
        ClassObject* cl_obj = nullptr;
        if (!rcall->target_handle) {
            cl_obj = current_this;
        } else if (dynamic_cast<ThisNode*>(rcall->target_handle.get())) {
            cl_obj = current_this;
        } else if (auto id = dynamic_cast<IdentifierNode*>(rcall->target_handle.get())) {
            std::string var_name = id->name;
            if (var_name == "this") {
                cl_obj = current_this;
            } else {
                if (context.has_active_frame()) {
                    LocalVar* local = context.lookup_local(var_name);
                    if (local && local->is_class_handle) {
                        cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                }
                if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_class_handle) {
                            cl_obj = engine.get_class_object(local->value.aval).get();
                            break;
                        }
                    }
                }
                if (!cl_obj) {
                    size_t nid = engine.get_net_id(scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                        cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                    }
                }
            }
        }
        if (!cl_obj && rcall->target_handle) {
            LogicVal hval = eval(rcall->target_handle.get(), scope);
            if (!hval.is_unknown() && hval.aval != 0) {
                cl_obj = engine.get_class_object(hval.aval).get();
            }
        }
        if (!cl_obj) {
            return LogicVal::make_known(32, 0);
        }

        ClassObject* prev_this = current_this;
        current_this = cl_obj;
        bool ok = engine.solver.solve(cl_obj, rcall->inline_constraints, scope, [&](ExpressionNode* e) {
            return eval(e, scope);
        });
        current_this = prev_this;
        return LogicVal::make_known(32, ok ? 1 : 0);
    }

    if (auto method_node = dynamic_cast<MethodCallNode*>(expr)) {
        if (method_node->target_expr) {
            std::string method = method_node->method_name;
            LogicVal tval = eval(method_node->target_expr.get(), scope);
            if (method == "size") {
                if (tval.is_unpacked) {
                    return LogicVal::make_known(32, (uint64_t)tval.unpacked_elements.size());
                }
                if (tval.is_string) {
                    return LogicVal::make_known(32, (uint64_t)tval.str_val.size());
                }
            }
            if (!tval.is_unpacked && tval.aval != 0) {
                auto cl_obj = engine.get_class_object(tval.aval).get();
                if (cl_obj) {
                    if (method == "randomize") {
                        std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                        ClassObject* prev_this = current_this;
                        current_this = cl_obj;
                        bool ok = engine.solver.solve(cl_obj, dummy_inline, scope, [&](ExpressionNode* e) {
                            return eval(e, scope);
                        });
                        current_this = prev_this;
                        return LogicVal::make_known(32, ok ? 1 : 0);
                    }
                    FunctionNode* fn = cl_obj->class_def ? cl_obj->class_def->find_function(method) : nullptr;
                    if (fn) {
                        std::vector<LogicVal> evaluated_args;
                        for (auto& a : method_node->args) evaluated_args.push_back(eval(a.get(), scope));
                        LogicVal res;
                        ClassObject* prev_this = current_this;
                        current_this = cl_obj;
                        eval_function(fn->name, evaluated_args, res);
                        current_this = prev_this;
                        return res;
                    }
                }
            }
        }
        std::string var_name = method_node->var_name;
        if (var_name.empty() && method_node->target_expr) {
            if (auto sma = dynamic_cast<StaticMemberAccessNode*>(method_node->target_expr.get())) {
                var_name = sma->class_type_name + "::" + sma->member_name;
            } else if (auto id = dynamic_cast<IdentifierNode*>(method_node->target_expr.get())) {
                var_name = id->name;
            }
        }

        if (engine.is_semaphore(var_name, scope)) {
            uint64_t handle_id = engine.get_semaphore_handle_id(var_name, scope, current_bp, &context);
            auto sobj = engine.get_semaphore(handle_id);
            if (sobj) {
                if (method_node->method_name == "try_get") {
                    int count = 1;
                    if (!method_node->args.empty()) {
                        LogicVal kval = eval(method_node->args[0].get(), scope);
                        count = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    if (sobj->keys >= count) {
                        sobj->keys -= count;
                        return LogicVal::make_known(32, 1);
                    } else {
                        return LogicVal::make_known(32, 0);
                    }
                }
            }
            return LogicVal::make_known(32, 0);
        }

        if (engine.is_mailbox(var_name, scope)) {
            uint64_t handle_id = engine.get_mailbox_handle_id(var_name, scope, current_bp, &context);
            auto mobj = engine.get_mailbox(handle_id);
            if (mobj) {
                if (method_node->method_name == "num") {
                    return LogicVal::make_known(32, (uint64_t)mobj->queue.size());
                }
                if (method_node->method_name == "try_put") {
                    if (!method_node->args.empty()) {
                        LogicVal msg = eval(method_node->args[0].get(), scope);
                        if (mobj->bound > 0 && mobj->queue.size() >= (size_t)mobj->bound) {
                            return LogicVal::make_known(32, 0);
                        }
                        if (!mobj->waiting_get_threads.empty()) {
                            auto front = mobj->waiting_get_threads.front();
                            mobj->waiting_get_threads.pop_front();
                            size_t wpid = front.pid;
                            if (wpid < engine.processes.size()) {
                                auto& wake_bp = engine.processes[wpid];
                                engine.evaluator.write_variable(front.dest_var_name, msg, wake_bp);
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
                        return LogicVal::make_known(32, 1);
                    }
                    return LogicVal::make_known(32, 0);
                }
                if (method_node->method_name == "try_get") {
                    if (mobj->queue.empty()) {
                        return LogicVal::make_known(32, 0);
                    }
                    LogicVal msg = mobj->queue.front();
                    mobj->queue.pop_front();
                    if (!method_node->args.empty()) {
                        if (auto id_node = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            if (current_bp) {
                                engine.evaluator.write_variable(id_node->name, msg, *current_bp);
                            }
                        }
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
                    return LogicVal::make_known(32, 1);
                }
                if (method_node->method_name == "try_peek") {
                    if (mobj->queue.empty()) {
                        return LogicVal::make_known(32, 0);
                    }
                    LogicVal msg = mobj->queue.front();
                    if (!method_node->args.empty()) {
                        if (auto id_node = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            if (current_bp) {
                                engine.evaluator.write_variable(id_node->name, msg, *current_bp);
                            }
                        }
                    }
                    return LogicVal::make_known(32, 1);
                }
            }
            return LogicVal::make_known(32, 0);
        }

        ClassObject* cl_obj = nullptr;
        if (var_name == "this" || var_name == "super") {
            cl_obj = current_this;
        } else {
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                    local->is_class_handle = true;
                    local->class_type_name = local->type_name;
                    cl_obj = engine.get_class_object(local->value.aval).get();
                }
            }
            if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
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
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                    cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                }
            }
            if (!cl_obj && var_name.find('.') != std::string::npos) {
                size_t last_dot = var_name.rfind('.');
                std::string base_path = var_name.substr(0, last_dot);
                std::string prop = var_name.substr(last_dot + 1);
                MemberAccessNode sub_man(base_path, prop);
                LogicVal handle_val = eval(&sub_man, scope);
                if (!handle_val.is_unknown() && handle_val.aval != 0) {
                    cl_obj = engine.get_class_object(handle_val.aval).get();
                }
            }
        }
        if (!cl_obj) {
            std::string hier_fn = var_name + "." + method_node->method_name;
            FunctionNode* target_fn = nullptr;
            if (engine.function_map.count(hier_fn)) {
                target_fn = engine.function_map.at(hier_fn);
            } else if (!scope.empty() && engine.function_map.count(scope + "." + hier_fn)) {
                target_fn = engine.function_map.at(scope + "." + hier_fn);
            }
            if (target_fn) {
                std::vector<LogicVal> evaluated_args;
                std::vector<ExpressionNode*> raw_args;
                for (auto& a : method_node->args) {
                    evaluated_args.push_back(eval(a.get(), scope));
                    raw_args.push_back(a.get());
                }
                LogicVal res;
                std::string fn_key = engine.function_map.count(hier_fn) ? hier_fn : (scope + "." + hier_fn);
                if (eval_function(fn_key, evaluated_args, res, raw_args)) {
                    return res;
                }
            }
        }
        if (cl_obj) {
            if (method_node->method_name == "randomize") {
                std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                ClassObject* prev_this = current_this;
                current_this = cl_obj;
                bool ok = engine.solver.solve(cl_obj, dummy_inline, scope, [&](ExpressionNode* e) {
                    return eval(e, scope);
                });
                current_this = prev_this;
                return LogicVal::make_known(32, ok ? 1 : 0);
            }
            FunctionNode* fn = nullptr;
            if (var_name == "super") {
                if (cl_obj->class_def && cl_obj->class_def->base_class) {
                    fn = cl_obj->class_def->base_class->find_function(method_node->method_name);
                }
            } else {
                std::string static_type = "";
                if (var_name == "this") static_type = cl_obj->class_type_name;
                else {
                    if (context.has_active_frame()) {
                        LocalVar* local = context.lookup_local(var_name);
                        if (local && local->is_class_handle) static_type = local->class_type_name;
                    }
                    if (static_type.empty() && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(var_name);
                            if (local && local->is_class_handle) { static_type = local->class_type_name; break; }
                        }
                    }
                    if (static_type.empty()) {
                        size_t nid = engine.get_net_id(scope, var_name);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            static_type = engine.get_class_type(var_name, scope);
                        }
                    }
                }
                const ClassNode* static_def = !static_type.empty() ? engine.get_class_def(static_type) : cl_obj->class_def;
                bool is_virt = false;
                if (static_def) is_virt = static_def->is_method_virtual(method_node->method_name);
                else if (cl_obj->class_def) is_virt = cl_obj->class_def->is_method_virtual(method_node->method_name);

                if (is_virt && cl_obj->class_def) {
                    fn = cl_obj->class_def->dispatch_function(method_node->method_name);
                } else if (static_def) {
                    fn = static_def->find_function(method_node->method_name);
                } else if (cl_obj->class_def) {
                    fn = cl_obj->class_def->find_function(method_node->method_name);
                }
            }

            if (fn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : method_node->args) arg_vals.push_back(eval(a.get(), scope));
                LogicVal res;
                if (fn->is_static) {
                    if (eval_static_class_method(cl_obj->class_type_name, fn, arg_vals, res, &method_node->args, scope)) {
                        return res;
                    }
                } else if (eval_class_method(cl_obj, fn, arg_vals, res)) {
                    return res;
                }
            }
        }
        CovergroupInstance* cg_inst = nullptr;
        if (!cl_obj) {
            uint64_t handle_id = 0;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_covergroup_handle) {
                    handle_id = local->value.aval;
                }
            }
            if (handle_id == 0 && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_covergroup_handle) {
                        handle_id = local->value.aval;
                        break;
                    }
                }
            }
            if (handle_id == 0) {
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                    handle_id = engine.netlist[nid].value.aval;
                }
            }
            if (handle_id != 0) {
                cg_inst = engine.get_covergroup_instance(handle_id).get();
            }
        }
        if (cg_inst) {
            if (method_node->method_name == "get_coverage" || method_node->method_name == "get_inst_coverage") {
                double cov = cg_inst->get_coverage();
                return LogicVal::make_real(cov);
            }
            if (method_node->method_name == "sample") {
                cg_inst->sample([&](ExpressionNode* e, const std::string& sc) {
                    return eval(e, sc.empty() ? scope : sc);
                });
                return LogicVal::make_known(32, 0);
            }
        }

        std::vector<LogicVal> array_elems;
        uint32_t a_elem_width = 32;
        bool a_is_signed = false;
        bool is_array = get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed);
        std::string method = method_node->method_name;

        if (method == "sum" || method == "product" || method == "and" || method == "or" || method == "xor") {
            if (method_node->args.size() > 1) {
                throw std::runtime_error("[CAS-DTINPCIL] Array reduction method '" + method + "' accepts at most one iterator argument per IEEE 1800-2023 section 7.12");
            }
            if (!is_array) {
                throw std::runtime_error("[CAS-DTINPCIL] Array reduction method '" + method + "' called on non-array target '" + var_name + "' per IEEE 1800-2023 section 7.12");
            }
            std::string iter_name = "item";
            if (!method_node->args.empty()) {
                if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                    iter_name = id->name;
                }
            }
            return eval_array_reduction(method, array_elems, a_elem_width, a_is_signed, method_node->with_expr.get(), iter_name, scope);
        }

        if (is_array) {
            std::string iter_name = "item";
            if (!method_node->args.empty()) {
                if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                    iter_name = id->name;
                }
            }
            if (method == "min" || method == "max" ||
                method == "unique" || method == "unique_index" ||
                method == "find" || method == "find_index" || method == "find_first" || method == "find_last" ||
                method == "find_first_index" || method == "find_last_index") {
                auto loc_res = eval_array_locator(method, array_elems, a_elem_width, a_is_signed, method_node->with_expr.get(), iter_name, scope);
                LogicVal res(a_elem_width, 0, 0);
                res.is_unpacked = true;
                res.unpacked_elements = std::move(loc_res);
                return res;
            }
        }

        QueueObject* q = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_queue) q = &local->queue_data;
        }
        if (!q && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_queue) {
                    q = &local->queue_data;
                    break;
                }
            }
        }
        if (!q) {
            q = engine.get_queue(var_name, scope);
        }
        if (!q && var_name.find('.') != std::string::npos) {
            size_t sdot = var_name.rfind('.');
            std::string obj_n = var_name.substr(0, sdot);
            std::string prop_n = var_name.substr(sdot + 1);
            ClassObject* cl_obj = nullptr;
            if (obj_n == "this" || obj_n == "super") {
                cl_obj = current_this;
            } else {
                if (context.has_active_frame()) {
                    LocalVar* local = context.lookup_local(obj_n);
                    if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                }
                if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                    }
                }
                if (!cl_obj) {
                    size_t nid = engine.get_net_id(scope, obj_n);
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
            std::string method = method_node->method_name;
            if (method == "size") {
                return LogicVal::make_known(32, q->size());
            } else if (method == "pop_front") {
                return q->pop_front();
            } else if (method == "pop_back") {
                return q->pop_back();
            } else if (method == "delete") {
                if (method_node->args.empty()) {
                    q->delete_all();
                } else {
                    LogicVal idx_v = eval(method_node->args[0].get(), scope);
                    if (!idx_v.is_unknown()) {
                        int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                        q->delete_at(idx);
                    }
                }
                return LogicVal::make_known(32, 0);
            } else if (method == "push_back") {
                if (!method_node->args.empty()) {
                    LogicVal v = eval(method_node->args[0].get(), scope);
                    q->push_back(v);
                }
                return LogicVal::make_known(32, q->size());
            } else if (method == "push_front") {
                if (!method_node->args.empty()) {
                    LogicVal v = eval(method_node->args[0].get(), scope);
                    q->push_front(v);
                }
                return LogicVal::make_known(32, q->size());
            }
        }

        DynamicArrayObject* da = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_dynamic_array) da = &local->dyn_array_data;
        }
        if (!da && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_dynamic_array) {
                    da = &local->dyn_array_data;
                    break;
                }
            }
        }
        if (!da && current_this && current_this->has_dynamic_array(var_name)) {
            da = current_this->get_dynamic_array(var_name);
        }
        if (!da) {
            da = engine.get_dynamic_array(var_name, scope);
        }

        if (da) {
            std::string method = method_node->method_name;
            if (method == "size") {
                return LogicVal::make_known(32, da->size());
            } else if (method == "delete") {
                da->delete_all();
                return LogicVal::make_known(32, 0);
            }
        }

        AssociativeArrayObject* assoc = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_associative_array) assoc = &local->assoc_array_data;
        }
        if (!assoc && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_associative_array) {
                    assoc = &local->assoc_array_data;
                    break;
                }
            }
        }
        if (!assoc) {
            assoc = engine.get_assoc_array(var_name, scope);
        }

        if (assoc) {
            std::string method = method_node->method_name;
            if (method == "size" || method == "num") {
                return LogicVal::make_known(32, assoc->size());
            } else if (method == "exists") {
                if (!method_node->args.empty()) {
                    LogicVal k = eval(method_node->args[0].get(), scope);
                    if (assoc->is_string_key) {
                        return LogicVal::make_known(1, assoc->exists(k.to_ascii_string()) ? 1 : 0);
                    } else {
                        uint64_t key = k.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            key &= ((1ULL << assoc->key_width) - 1);
                        }
                        return LogicVal::make_known(1, assoc->exists(key) ? 1 : 0);
                    }
                }
                return LogicVal::make_known(1, 0);
            } else if (method == "first" || method == "last") {
                bool is_first = (method == "first");
                if (assoc->is_string_key) {
                    std::string out_k;
                    bool ok = is_first ? assoc->first(out_k) : assoc->last(out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = out_k;
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) { lv->value = sv; written = true; }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) { lv->value = sv; written = true; break; }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    engine.netlist[net_id].set(sv);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                } else {
                    uint64_t out_k = 0;
                    bool ok = is_first ? assoc->first(out_k) : assoc->last(out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) {
                                    lv->value = LogicOps::cast_width(LogicVal(64, out_k, 0), lv->width, lv->is_signed);
                                    written = true;
                                }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) {
                                        lv->value = LogicOps::cast_width(LogicVal(64, out_k, 0), lv->width, lv->is_signed);
                                        written = true;
                                        break;
                                    }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    LogicVal casted = LogicOps::cast_width(LogicVal(64, out_k, 0), engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                    engine.netlist[net_id].set(casted);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                }
            } else if (method == "next" || method == "prev") {
                bool is_next = (method == "next");
                if (assoc->is_string_key) {
                    std::string in_out_k;
                    if (!method_node->args.empty()) {
                        LogicVal kv = eval(method_node->args[0].get(), scope);
                        in_out_k = kv.to_ascii_string();
                    }
                    bool ok = is_next ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = in_out_k;
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) { lv->value = sv; written = true; }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) { lv->value = sv; written = true; break; }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    engine.netlist[net_id].set(sv);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                } else {
                    uint64_t in_out_k = 0;
                    if (!method_node->args.empty()) {
                        LogicVal kv = eval(method_node->args[0].get(), scope);
                        in_out_k = kv.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            in_out_k &= ((1ULL << assoc->key_width) - 1);
                        }
                    }
                    bool ok = is_next ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) {
                                    lv->value = LogicOps::cast_width(LogicVal(64, in_out_k, 0), lv->width, lv->is_signed);
                                    written = true;
                                }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) {
                                        lv->value = LogicOps::cast_width(LogicVal(64, in_out_k, 0), lv->width, lv->is_signed);
                                        written = true;
                                        break;
                                    }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    LogicVal casted = LogicOps::cast_width(LogicVal(64, in_out_k, 0), engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                    engine.netlist[net_id].set(casted);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                }
            } else if (method == "delete") {
                if (method_node->args.empty()) {
                    assoc->delete_all();
                } else {
                    LogicVal k = eval(method_node->args[0].get(), scope);
                    if (assoc->is_string_key) {
                        assoc->delete_key(k.to_ascii_string());
                    } else {
                        uint64_t key = k.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            key &= ((1ULL << assoc->key_width) - 1);
                        }
                        assoc->delete_key(key);
                    }
                }
                return LogicVal::make_known(32, 0);
            }
        }

        // IEEE 1800-2023 Â§6.16: String Built-in Methods
        std::string sm = method_node->method_name;
        if (sm == "len" || sm == "putc" || sm == "getc" || sm == "toupper" || sm == "tolower" ||
            sm == "compare" || sm == "icompare" || sm == "substr" || sm == "atoi" ||
            sm == "atohex" || sm == "atooct" || sm == "atobin" || sm == "atoreal") {

            LocalVar* local_target = nullptr;
            size_t net_target_id = (size_t)-1;
            LogicVal str_val;
            bool found_target = false;
            std::string var_tname = "";

            if (context.has_active_frame()) {
                local_target = context.lookup_local(var_name);
                if (local_target) {
                    str_val = local_target->value;
                    var_tname = local_target->type_name;
                    found_target = true;
                }
            }
            if (!found_target && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* lv = it->local_frame.get_var(var_name);
                    if (lv) {
                        local_target = lv;
                        str_val = lv->value;
                        var_tname = lv->type_name;
                        found_target = true;
                        break;
                    }
                }
            }
            if (!found_target) {
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1) {
                    net_target_id = nid;
                    str_val = engine.netlist[nid].value;
                    var_tname = engine.netlist[nid].type_name;
                    found_target = true;
                }
            }
            if (!found_target && current_this && current_this->has_property(var_name)) {
                str_val = current_this->get_property(var_name);
                found_target = true;
            }

            if (!found_target) {
                std::string cur_s = scope;
                while (true) {
                    std::string s_id = cur_s.empty() ? var_name : (cur_s + "." + var_name);
                    if (engine.param_val_map.count(s_id)) {
                        str_val = engine.param_val_map.at(s_id);
                        var_tname = "string";
                        found_target = true;
                        break;
                    }
                    if (cur_s.empty()) break;
                    auto d = cur_s.rfind('.');
                    if (d == std::string::npos) cur_s.clear();
                    else cur_s = cur_s.substr(0, d);
                }
            }

            if (!found_target) {
                size_t b_open = var_name.find('[');
                if (b_open != std::string::npos && var_name.back() == ']') {
                    std::string base_id = var_name.substr(0, b_open);
                    std::string idx_str = var_name.substr(b_open + 1, var_name.size() - b_open - 2);
                    std::unique_ptr<ExpressionNode> idx_expr;
                    if (!idx_str.empty() && (std::isdigit(idx_str[0]) || idx_str[0] == '-')) {
                        idx_expr = std::make_unique<NumberNode>(std::stoll(idx_str), 32);
                    } else if (!idx_str.empty()) {
                        idx_expr = std::make_unique<IdentifierNode>(idx_str);
                    }
                    if (idx_expr) {
                        try {
                            IndexSelectNode isn(base_id, std::move(idx_expr));
                            str_val = eval(&isn, scope);
                            var_tname = "string";
                            found_target = true;
                        } catch (...) {}
                    }
                }
            }

            if (!found_target || (!str_val.is_string && var_tname != "string")) {
                throw std::runtime_error("[CAS-DTINPCIL] Non-string target '" + var_name + "' called string method '" + sm + "()' per IEEE 1800-2023 section 6.16");
            }

            if (sm == "len") {
                return LogicVal::make_known(32, (uint64_t)str_val.str_val.size(), true);
            }
            if (sm == "toupper") {
                std::string s = str_val.str_val;
                for (char& c : s) c = (char)std::toupper((unsigned char)c);
                return LogicVal::make_string(s);
            }
            if (sm == "tolower") {
                std::string s = str_val.str_val;
                for (char& c : s) c = (char)std::tolower((unsigned char)c);
                return LogicVal::make_string(s);
            }
            if (sm == "getc") {
                int idx = 0;
                if (!method_node->args.empty()) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    idx = (int)iv.to_signed();
                }
                if (idx < 0 || idx >= (int)str_val.str_val.size()) {
                    return LogicVal::make_known(32, 0);
                }
                uint8_t byte_val = (uint8_t)str_val.str_val[idx];
                return LogicVal::make_known(32, byte_val);
            }
            if (sm == "putc") {
                if (method_node->args.size() >= 2) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    LogicVal cv = eval(method_node->args[1].get(), scope);
                    int idx = (int)iv.to_signed();
                    if (idx >= 0 && idx < (int)str_val.str_val.size()) {
                        str_val.str_val[idx] = (char)(cv.aval & 0xFF);
                        if (local_target) {
                            local_target->value = str_val;
                        } else if (net_target_id != (size_t)-1) {
                            engine.netlist[net_target_id].set(str_val);
                        } else if (current_this) {
                            current_this->set_property(var_name, str_val);
                        }
                    }
                }
                return LogicVal::make_known(32, 0);
            }
            if (sm == "compare") {
                std::string cmp_s = "";
                if (!method_node->args.empty()) {
                    LogicVal sv = eval(method_node->args[0].get(), scope);
                    cmp_s = sv.str_val;
                }
                int res = 0;
                if (str_val.str_val < cmp_s) res = -1;
                else if (str_val.str_val > cmp_s) res = 1;
                return LogicVal::make_known(32, (uint64_t)(int64_t)res, true);
            }
            if (sm == "icompare") {
                std::string cmp_s = "";
                if (!method_node->args.empty()) {
                    LogicVal sv = eval(method_node->args[0].get(), scope);
                    cmp_s = sv.str_val;
                }
                std::string s1_up = str_val.str_val;
                std::string s2_up = cmp_s;
                for (char& c : s1_up) c = (char)std::toupper((unsigned char)c);
                for (char& c : s2_up) c = (char)std::toupper((unsigned char)c);
                int res = 0;
                if (s1_up < s2_up) res = -1;
                else if (s1_up > s2_up) res = 1;
                return LogicVal::make_known(32, (uint64_t)(int64_t)res, true);
            }
            if (sm == "substr") {
                int i = 0, j = 0;
                if (method_node->args.size() >= 2) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    LogicVal jv = eval(method_node->args[1].get(), scope);
                    i = (int)iv.to_signed();
                    j = (int)jv.to_signed();
                }
                if (i < 0 || j < i || j >= (int)str_val.str_val.size()) {
                    return LogicVal::make_string("");
                }
                return LogicVal::make_string(str_val.str_val.substr(i, j - i + 1));
            }
            if (sm == "atoi") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    bool neg = false;
                    if (k < s.size() && (s[k] == '+' || s[k] == '-')) {
                        if (s[k] == '-') neg = true;
                        k++;
                    }
                    int64_t acc = 0;
                    while (k < s.size() && (std::isdigit((unsigned char)s[k]) || s[k] == '_')) {
                        if (s[k] != '_') {
                            acc = acc * 10 + (s[k] - '0');
                        }
                        k++;
                    }
                    if (neg) acc = -acc;
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atohex") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    if (k + 1 < s.size() && s[k] == '0' && (s[k+1] == 'x' || s[k+1] == 'X')) k += 2;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c >= '0' && c <= '9') acc = (acc << 4) | (c - '0');
                        else if (c >= 'a' && c <= 'f') acc = (acc << 4) | (c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F') acc = (acc << 4) | (c - 'A' + 10);
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atooct") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c >= '0' && c <= '7') acc = (acc << 3) | (c - '0');
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atobin") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c == '0' || c == '1') acc = (acc << 1) | (c - '0');
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atoreal") {
                double r = 0.0;
                try {
                    r = std::stod(str_val.str_val);
                } catch (...) {}
                return LogicVal::make_real(r);
            }
        }
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);

        std::string type_name = "";
        if (current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && !local->type_name.empty()) {
                    type_name = local->type_name;
                    break;
                }
            }
        }
        if (type_name.empty() && context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && !local->type_name.empty()) type_name = local->type_name;
        }
        if (type_name.empty()) {
            if (engine.var_to_enum_type.find(scoped_var) != engine.var_to_enum_type.end()) {
                type_name = engine.var_to_enum_type.at(scoped_var);
            } else if (engine.var_to_enum_type.find(var_name) != engine.var_to_enum_type.end()) {
                type_name = engine.var_to_enum_type.at(var_name);
            } else if (engine.net_map.find(scoped_var) != engine.net_map.end()) {
                type_name = engine.netlist[engine.net_map.at(scoped_var)].type_name;
            } else if (engine.net_map.find(var_name) != engine.net_map.end()) {
                type_name = engine.netlist[engine.net_map.at(var_name)].type_name;
            }
        }

        const EnumType* et = nullptr;
        std::string scoped_type = scope.empty() ? type_name : (scope + "." + type_name);
        if (!type_name.empty()) {
            if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_type);
            } else if (engine.enum_types.find(type_name) != engine.enum_types.end()) {
                et = &engine.enum_types.at(type_name);
            }
        }
        if (!et) {
            if (engine.enum_types.find(scoped_var) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_var);
            } else if (engine.enum_types.find(var_name) != engine.enum_types.end()) {
                et = &engine.enum_types.at(var_name);
            }
        }

        if (!et) return LogicVal::make_x(1);

        LogicVal cur_val;
        if (method_node->target_expr) {
            cur_val = eval(method_node->target_expr.get(), scope);
        } else {
            IdentifierNode id_expr(var_name);
            cur_val = eval(&id_expr, scope);
        }

        std::string mname = method_node->method_name;
        if (mname == "name") {
            std::string name_str = et->get_name(cur_val);
            return LogicVal::make_string(name_str);
        } else if (mname == "num") {
            return LogicVal::make_known(32, (uint64_t)et->members.size());
        } else if (mname == "first") {
            return et->first();
        } else if (mname == "last") {
            return et->last();
        } else if (mname == "next") {
            int64_t n = 1;
            if (!method_node->args.empty() && method_node->args[0]) {
                LogicVal n_val = eval(method_node->args[0].get(), scope);
                n = (int64_t)n_val.aval;
            }
            return et->next(cur_val, n);
        } else if (mname == "prev") {
            int64_t n = 1;
            if (!method_node->args.empty() && method_node->args[0]) {
                LogicVal n_val = eval(method_node->args[0].get(), scope);
                n = (int64_t)n_val.aval;
            }
            return et->prev(cur_val, n);
        }
        return LogicVal::make_x(et->width);
    }

    handled = false;
    return LogicVal::make_x(1);
}
