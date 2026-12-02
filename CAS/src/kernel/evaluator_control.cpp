#include "evaluator_internal.hpp"

bool Evaluator::exec_control_flow_stmt(StatementNode* stmt, BoundProcess& bp) {
    if (dynamic_cast<LetStatementNode*>(stmt)) {
        return true;
    }

    if (dynamic_cast<BreakStatementNode*>(stmt)) {
        bp.loop_break = true;
        return true;
    }

    if (dynamic_cast<ContinueStatementNode*>(stmt)) {
        bp.loop_continue = true;
        return true;
    }

    if (auto ds = dynamic_cast<DisableStatementNode*>(stmt)) {
        bp.disabled_block = ds->target;
        for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
            auto& proc = engine.processes[pid];
            if (proc.completed) continue;
            bool match_task = false;
            for (const auto& frame : proc.call_stack) {
                if (frame.task_name == ds->target ||
                    (frame.task_name.size() > ds->target.size() &&
                     frame.task_name.substr(frame.task_name.size() - ds->target.size() - 1) == "." + ds->target)) {
                    match_task = true;
                    break;
                }
            }
            if (!match_task) {
                for (auto* s : proc.dynamic_statements) {
                    if (auto tc = dynamic_cast<TaskCallNode*>(s)) {
                        if (tc->task_name == ds->target ||
                            (tc->task_name.size() > ds->target.size() &&
                             tc->task_name.substr(tc->task_name.size() - ds->target.size() - 1) == "." + ds->target)) {
                            match_task = true;
                            break;
                        }
                    }
                }
            }
            if (!match_task) {
                for (const auto& nb : proc.named_blocks) {
                    if (nb == ds->target ||
                        (nb.size() > ds->target.size() &&
                         nb.substr(nb.size() - ds->target.size() - 1) == "." + ds->target) ||
                        (ds->target.size() > nb.size() &&
                         ds->target.substr(ds->target.size() - nb.size() - 1) == "." + nb)) {
                        match_task = true;
                        break;
                    }
                }
            }
            if (!match_task && proc.proc) {
                for (auto& s : proc.proc->body) {
                    if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                        if (blk->name == ds->target ||
                            (blk->name.size() > ds->target.size() &&
                             blk->name.substr(blk->name.size() - ds->target.size() - 1) == "." + ds->target) ||
                            (ds->target.size() > blk->name.size() &&
                             ds->target.substr(ds->target.size() - blk->name.size() - 1) == "." + blk->name)) {
                            match_task = true;
                            break;
                        }
                    }
                }
            }
            if (match_task && pid != bp.pid) {
                proc.completed = true;
                proc.is_delayed = false;
                proc.wait_target.active = false;
                proc.call_stack.clear();
                proc.dynamic_statements.clear();
                proc.is_looping = false;
                engine.scheduler.notify_parent_child_completed(proc.pid);
            }
        }
        return true;
    }

    if (auto ret_node = dynamic_cast<ReturnStatementNode*>(stmt)) {
        LogicVal ret_val;
        bool has_expr = (ret_node->expr != nullptr);
        if (has_expr) {
            ret_val = eval_expr(ret_node->expr.get(), bp.scope);
        }
        if (expr_eval.get_context().has_active_frame()) {
            expr_eval.get_context().propagate_return(has_expr, ret_val);
        }
        if (!bp.call_stack.empty()) {
            bp.call_stack.back().returned = true;
            bp.call_stack.back().pc = bp.call_stack.back().flattened_body.size();
        }
        return true;
    }
    if (auto imp_stmt = dynamic_cast<ImportStatementNode*>(stmt)) {
        for (const auto& imp : imp_stmt->imports) {
            if (imp.second == "*") {
                bp.active_wildcard_imports.push_back(imp.first);
            } else {
                bp.active_explicit_imports[imp.second] = imp;
            }
        }
        return true;
    }

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        auto saved_wc = bp.active_wildcard_imports;
        auto saved_exp = bp.active_explicit_imports;
        for (auto& s : blk->statements) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
            execute_statement(s.get(), bp);
            if (!bp.disabled_block.empty()) {
                if (bp.disabled_block == blk->name || 
                    (!blk->name.empty() && blk->name.size() > bp.disabled_block.size() &&
                     blk->name.substr(blk->name.size() - bp.disabled_block.size() - 1) == "." + bp.disabled_block)) {
                    bp.disabled_block.clear();
                    bp.active_wildcard_imports = std::move(saved_wc);
                    bp.active_explicit_imports = std::move(saved_exp);
                    return true;
                }
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return true;
            }
            if (has_returned(bp) || bp.loop_break || bp.loop_continue) {
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return true;
            }
            if (!engine.scheduler.is_active()) {
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return true;
            }
        }
        bp.active_wildcard_imports = std::move(saved_wc);
        bp.active_explicit_imports = std::move(saved_exp);
        if (!bp.disabled_block.empty()) {
            if (bp.disabled_block == blk->name || 
                (!blk->name.empty() && blk->name.size() > bp.disabled_block.size() &&
                 blk->name.substr(blk->name.size() - bp.disabled_block.size() - 1) == "." + bp.disabled_block)) {
                bp.disabled_block.clear();
            }
        }
        return true;
    }

    if (auto for_stmt = dynamic_cast<ForStatementNode*>(stmt)) {
        expr_eval.get_context().push_frame(bp.scope + ".for");
        if (for_stmt->init_stmt) execute_statement(for_stmt->init_stmt.get(), bp);

        uint64_t for_iters = 0;
        while (eval_expr(for_stmt->condition.get(), bp.scope).to_bool()) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : for_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (for_stmt->step_stmt) execute_statement(for_stmt->step_stmt.get(), bp);
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            for_iters++;
            if (for_iters > 2000000) {
                std::cout << "[ERROR FOR LOOP] for loop in " << bp.scope << " exceeded 2000000 iters!\n" << std::flush;
                break;
            }
        }
        expr_eval.get_context().pop_frame();
        return true;
    }

    if (auto fe_stmt = dynamic_cast<ForeachStatementNode*>(stmt)) {
        std::vector<ArrayDimInfo> dims;
        // 1. Check local variable
        if (expr_eval.get_context().has_active_frame()) {
            LocalVar* local = expr_eval.get_context().lookup_local(fe_stmt->array_name);
            if (local) {
                if (!local->dimensions.empty()) {
                    dims = local->dimensions;
                } else if (local->is_dynamic_array) {
                    dims.push_back({0, (int64_t)local->dyn_array_data.size() - 1, true, true, false});
                } else if (local->is_queue) {
                    dims.push_back({0, (int64_t)local->queue_data.size() - 1, true, false, true});
                }
            }
        }
        // 2. Check call stack
        if (dims.empty() && !bp.call_stack.empty()) {
            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(fe_stmt->array_name);
                if (local) {
                    if (!local->dimensions.empty()) {
                        dims = local->dimensions;
                    } else if (local->is_dynamic_array) {
                        dims.push_back({0, (int64_t)local->dyn_array_data.size() - 1, true, true, false});
                    } else if (local->is_queue) {
                        dims.push_back({0, (int64_t)local->queue_data.size() - 1, true, false, true});
                    }
                    break;
                }
            }
        }
        // 3. Check class member in current_this
        if (dims.empty() && expr_eval.get_current_this()) {
            auto obj = expr_eval.get_current_this();
            if (obj->has_dynamic_array(fe_stmt->array_name)) {
                auto da = obj->get_dynamic_array(fe_stmt->array_name);
                dims.push_back({0, (int64_t)da->size() - 1, true, true, false});
            } else if (obj->class_def) {
                auto mvar = obj->class_def->find_member_var(fe_stmt->array_name);
                if (mvar) {
                    for (const auto& udim : mvar->unpacked_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (udim.first) b1 = eval_expr(udim.first.get(), bp.scope).to_signed();
                        if (udim.second) b2 = eval_expr(udim.second.get(), bp.scope).to_signed();
                        dims.push_back({b1, b2, true, false, false});
                    }
                }
            }
        }
        // 4. Check engine dynamic array / queue
        if (dims.empty()) {
            DynamicArrayObject* da = engine.get_dynamic_array(fe_stmt->array_name, bp.scope);
            if (da) {
                dims.push_back({0, (int64_t)da->size() - 1, true, true, false});
            } else {
                QueueObject* q = engine.get_queue(fe_stmt->array_name, bp.scope);
                if (q) {
                    dims.push_back({0, (int64_t)q->size() - 1, true, false, true});
                }
            }
        }
        // 5. Check engine.memory_map
        if (dims.empty()) {
            std::string scoped_var = bp.scope.empty() ? fe_stmt->array_name : (bp.scope + "." + fe_stmt->array_name);
            std::string mem_key = "";
            if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
            else if (engine.memory_map.find(fe_stmt->array_name) != engine.memory_map.end()) mem_key = fe_stmt->array_name;
            if (!mem_key.empty()) {
                const auto& mem = engine.memory_map.at(mem_key);
                dims = mem.dimensions;
            }
        }
        // 6. Check engine.var_dimensions
        if (dims.empty()) {
            std::string scoped_var = bp.scope.empty() ? fe_stmt->array_name : (bp.scope + "." + fe_stmt->array_name);
            if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
                dims = engine.var_dimensions.at(scoped_var).dimensions;
            } else if (engine.var_dimensions.find(fe_stmt->array_name) != engine.var_dimensions.end()) {
                dims = engine.var_dimensions.at(fe_stmt->array_name).dimensions;
            }
        }
        // 7. Check engine.netlist
        if (dims.empty()) {
            size_t nid = engine.get_net_id(bp.scope, fe_stmt->array_name);
            if (nid != (size_t)-1) {
                const auto& net = engine.netlist[nid];
                if (net.width > 1) {
                    dims.push_back({(int64_t)net.width - 1, 0, false, false, false});
                }
            }
        }

        expr_eval.get_context().push_frame(bp.scope + ".foreach");
        for (const auto& var : fe_stmt->loop_vars) {
            if (!var.empty()) {
                expr_eval.get_context().declare_local(var, 32, true);
            }
        }

        std::function<void(size_t)> run_dim = [&](size_t dim_idx) {
            if (has_returned(bp) || bp.loop_break) return;
            if (dim_idx >= fe_stmt->loop_vars.size() || dim_idx >= dims.size()) {
                for (auto& s : fe_stmt->body) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) break;
                    execute_statement(s.get(), bp);
                }
                if (bp.loop_continue) bp.loop_continue = false;
                return;
            }

            const auto& dim = dims[dim_idx];
            const std::string& var = fe_stmt->loop_vars[dim_idx];

            if (dim.size() <= 0 || ((dim.is_dynamic || dim.is_queue) && dim.right < dim.left)) {
                return;
            }

            int64_t start = dim.left;
            int64_t end = dim.right;
            int64_t step = (start <= end) ? 1 : -1;

            for (int64_t val = start; ; val += step) {
                if (has_returned(bp) || bp.loop_break) break;
                if (!var.empty()) {
                    expr_eval.get_context().set_local_value(var, LogicVal::make_known(32, (uint64_t)val));
                }
                run_dim(dim_idx + 1);
                if (has_returned(bp) || bp.loop_break) break;
                if (val == end) break;
            }
        };

        if (!dims.empty() && !fe_stmt->loop_vars.empty()) {
            run_dim(0);
        }
        if (bp.loop_break) bp.loop_break = false;
        expr_eval.get_context().pop_frame();
        return true;
    }

    if (auto while_stmt = dynamic_cast<WhileStatementNode*>(stmt)) {
        uint64_t while_iters = 0;
        while (eval_expr(while_stmt->condition.get(), bp.scope).to_bool()) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : while_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            while_iters++;
            if (while_iters > 2000000) {
                std::cout << "[ERROR WHILE LOOP] while loop in " << bp.scope << " exceeded 2000000 iters!\n" << std::flush;
                break;
            }
        }
        return true;
    }

    if (auto do_while_stmt = dynamic_cast<DoWhileStatementNode*>(stmt)) {
        uint64_t iters = 0;
        do {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : do_while_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            iters++;
            if (iters > 100000) break;
        } while (eval_expr(do_while_stmt->condition.get(), bp.scope).to_bool());
        return true;
    }

    if (auto rep_stmt = dynamic_cast<RepeatStatementNode*>(stmt)) {
        LogicVal count_val = eval_expr(rep_stmt->count_expr.get(), bp.scope);
        uint64_t count = count_val.is_unknown() ? 0 : count_val.aval;
        if (count > 50000) {
            std::cout << "[ERROR REPEAT LOOP] repeat in " << bp.scope << " exceeded 50000 count (" << count << ")!\n" << std::flush;
            count = 50000;
        }
        for (uint64_t i = 0; i < count; ++i) {
            if (has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : rep_stmt->body) {
                if (has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (!bp.disabled_block.empty()) break;
        }
        return true;
    }

    if (auto fv_stmt = dynamic_cast<ForeverStatementNode*>(stmt)) {
        while (engine.scheduler.is_active() && !bp.completed && !bp.is_delayed && bp.waiting_event_id == (size_t)-1 && !bp.is_waiting_sync && !bp.is_waiting_cycle) {
            if (has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : fv_stmt->body) {
                if (has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
                if (!engine.scheduler.is_active() || bp.completed || bp.is_delayed || bp.waiting_event_id != (size_t)-1 || bp.is_waiting_sync || bp.is_waiting_cycle || !bp.disabled_block.empty()) break;
            }
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (!bp.disabled_block.empty()) break;
        }
        return true;
    }

    if (auto if_stmt = dynamic_cast<IfStatementNode*>(stmt)) {
        if (if_stmt->modifier == DecisionModifier::NONE) {
            LogicVal cond = eval_expr(if_stmt->condition.get(), bp.scope);
            if (cond.to_bool()) {
                for (auto& s : if_stmt->then_branch) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return true;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return true;
                }
            } else {
                for (auto& s : if_stmt->else_branch) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return true;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return true;
                }
            }
            return true;
        }

        // Handle unique, unique0, priority if chain (§12.5)
        struct IfArm {
            ExpressionNode* cond;
            const std::vector<std::unique_ptr<StatementNode>>* body;
        };
        std::vector<IfArm> arms;
        arms.push_back({ if_stmt->condition.get(), &if_stmt->then_branch });

        const IfStatementNode* cur = if_stmt;
        const std::vector<std::unique_ptr<StatementNode>>* final_else = nullptr;

        while (cur->else_branch.size() == 1) {
            auto next_if = dynamic_cast<const IfStatementNode*>(cur->else_branch[0].get());
            if (next_if && next_if->modifier == DecisionModifier::NONE) {
                arms.push_back({ next_if->condition.get(), &next_if->then_branch });
                cur = next_if;
            } else {
                break;
            }
        }
        if (!cur->else_branch.empty()) {
            final_else = &cur->else_branch;
        }

        std::string loc_file = !if_stmt->src_file.empty() ? if_stmt->src_file : "unknown";
        size_t loc_line = if_stmt->src_line;

        if (if_stmt->modifier == DecisionModifier::PRIORITY) {
            int first_match = -1;
            bool any_cond_unknown = false;
            for (size_t i = 0; i < arms.size(); ++i) {
                LogicVal cv = eval_expr(arms[i].cond, bp.scope);
                if (cv.is_unknown()) any_cond_unknown = true;
                if (cv.to_bool()) {
                    first_match = (int)i;
                    break;
                }
            }
            if (first_match >= 0) {
                for (auto& s : *arms[first_match].body) {
                    if (has_returned(bp)) return true;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp)) return true;
                    if (!engine.scheduler.is_active()) return true;
                }
            } else if (final_else) {
                for (auto& s : *final_else) {
                    if (has_returned(bp)) return true;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp)) return true;
                    if (!engine.scheduler.is_active()) return true;
                }
            } else if (!any_cond_unknown) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: priority if/case condition failed to match");
            }
            return true;
        }

        // UNIQUE or UNIQUE0
        int match_count = 0;
        int first_match = -1;
        bool any_cond_unknown = false;
        for (size_t i = 0; i < arms.size(); ++i) {
            LogicVal cv = eval_expr(arms[i].cond, bp.scope);
            if (cv.is_unknown()) any_cond_unknown = true;
            if (cv.to_bool()) {
                match_count++;
                if (first_match < 0) first_match = (int)i;
            }
        }

        if (!any_cond_unknown) {
            if (match_count > 1) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case multiple conditions matched simultaneously");
            } else if (match_count == 0 && if_stmt->modifier == DecisionModifier::UNIQUE && !final_else) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case condition failed to match");
            }
        }

        if (first_match >= 0) {
            for (auto& s : *arms[first_match].body) {
                if (has_returned(bp)) return true;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return true;
                if (!engine.scheduler.is_active()) return true;
            }
        } else if (final_else) {
            for (auto& s : *final_else) {
                if (has_returned(bp)) return true;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return true;
                if (!engine.scheduler.is_active()) return true;
            }
        }
        return true;
    }

    if (auto case_stmt = dynamic_cast<CaseStatementNode*>(stmt)) {
        LogicVal sel_val = eval_expr(case_stmt->selector.get(), bp.scope);
        const CaseItem* default_item = nullptr;

        auto test_match = [&](ExpressionNode* expr) -> bool {
            if (!expr) return false;
            LogicVal item_val = eval_expr(expr, bp.scope);
            if (case_stmt->case_type == CaseType::CASEZ) {
                return LogicOps::casez_eq(sel_val, item_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASEX) {
                return LogicOps::casex_eq(sel_val, item_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASE_INSIDE) {
                return LogicOps::casez_eq(item_val, sel_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASE_MATCHES) {
                return true;
            } else {
                return LogicOps::case_eq(sel_val, item_val).to_bool();
            }
        };

        auto in_range = [](const LogicVal& v, const LogicVal& lo, const LogicVal& hi) -> bool {
            if (v.is_unknown() || lo.is_unknown() || hi.is_unknown()) return false;
            if (v.is_signed) {
                int64_t val = v.to_signed();
                int64_t l = lo.to_signed();
                int64_t h = hi.to_signed();
                return (l <= val && val <= h) || (h <= val && val <= l);
            } else {
                uint64_t val = v.aval;
                uint64_t l = lo.aval;
                uint64_t h = hi.aval;
                return (l <= val && val <= h) || (h <= val && val <= l);
            }
        };

        if (case_stmt->modifier == DecisionModifier::NONE) {
            bool branch_taken = false;
            for (const auto& item : case_stmt->items) {
                if (item.is_default) {
                    default_item = &item;
                    continue;
                }

                bool item_matched = false;
                for (const auto& r : item.range_exprs) {
                    LogicVal low = eval_expr(r.first.get(), bp.scope);
                    LogicVal high = eval_expr(r.second.get(), bp.scope);
                    if (in_range(sel_val, low, high)) {
                        item_matched = true;
                        break;
                    }
                }
                if (!item_matched && !item.match_exprs.empty()) {
                    for (const auto& m_expr : item.match_exprs) {
                        if (test_match(m_expr.get())) {
                            item_matched = true;
                            break;
                        }
                    }
                } else if (!item_matched && item.match_expr) {
                    item_matched = test_match(item.match_expr.get());
                }

                if (item_matched) {
                    for (auto& s : item.statements) {
                        execute_statement(s.get(), bp);
                        if (!engine.scheduler.is_active()) return true;
                    }
                    branch_taken = true;
                    break;
                }
            }
            if (!branch_taken && default_item) {
                for (auto& s : default_item->statements) {
                    execute_statement(s.get(), bp);
                    if (!engine.scheduler.is_active()) return true;
                }
            }
            return true;
        }

        // Modified case: PRIORITY, UNIQUE, UNIQUE0
        std::string loc_file = !case_stmt->src_file.empty() ? case_stmt->src_file : "unknown";
        size_t loc_line = case_stmt->src_line;

        const CaseItem* first_matched_item = nullptr;
        int match_count = 0;

        for (const auto& item : case_stmt->items) {
            if (item.is_default) {
                default_item = &item;
                continue;
            }

            bool item_matched = false;
            for (const auto& r : item.range_exprs) {
                LogicVal low = eval_expr(r.first.get(), bp.scope);
                LogicVal high = eval_expr(r.second.get(), bp.scope);
                if (in_range(sel_val, low, high)) {
                    item_matched = true;
                    break;
                }
            }
            if (!item_matched && !item.match_exprs.empty()) {
                for (const auto& m_expr : item.match_exprs) {
                    if (test_match(m_expr.get())) {
                        item_matched = true;
                        break;
                    }
                }
            } else if (!item_matched && item.match_expr) {
                item_matched = test_match(item.match_expr.get());
            }

            if (item_matched) {
                match_count++;
                if (!first_matched_item) {
                    first_matched_item = &item;
                }
            }
        }

        if (!sel_val.is_unknown()) {
            if (case_stmt->modifier == DecisionModifier::PRIORITY) {
                if (match_count == 0 && !default_item) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: priority if/case condition failed to match");
                }
            } else {
                // UNIQUE or UNIQUE0
                if (match_count > 1) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case multiple conditions matched simultaneously");
                } else if (match_count == 0 && case_stmt->modifier == DecisionModifier::UNIQUE && !default_item) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case condition failed to match");
                }
            }
        }

        if (first_matched_item) {
            for (auto& s : first_matched_item->statements) {
                if (has_returned(bp)) return true;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return true;
                if (!engine.scheduler.is_active()) return true;
            }
        } else if (default_item) {
            for (auto& s : default_item->statements) {
                if (has_returned(bp)) return true;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return true;
                if (!engine.scheduler.is_active()) return true;
            }
        }
        return true;
    }

    if (auto rcs = dynamic_cast<RandCaseStatementNode*>(stmt)) {
        std::vector<int64_t> weights;
        weights.reserve(rcs->items.size());
        int64_t total_weight = 0;
        for (const auto& item : rcs->items) {
            int64_t w = 0;
            if (item.weight) {
                LogicVal wv = eval_expr(item.weight.get(), bp.scope);
                int64_t sw = wv.to_signed();
                if (sw > 0) w = sw;
            }
            weights.push_back(w);
            total_weight += w;
        }
        if (total_weight > 0) {
            std::uniform_int_distribution<int64_t> dist(0, total_weight - 1);
            int64_t r = dist(engine.rng);
            int64_t cum = 0;
            for (size_t i = 0; i < rcs->items.size(); ++i) {
                if (weights[i] <= 0) continue;
                cum += weights[i];
                if (r < cum) {
                    if (rcs->items[i].stmt) {
                        execute_statement(rcs->items[i].stmt.get(), bp);
                    }
                    break;
                }
            }
        }
        return true;
    }

    if (auto rseq = dynamic_cast<RandSequenceStatementNode*>(stmt)) {
        execute_randsequence(rseq, bp);
        return true;
    }

    if (auto delay = dynamic_cast<DelayStatementNode*>(stmt)) {
        return true;
    }

    return false;
}
