#include "evaluator_internal.hpp"

bool Evaluator::exec_blocking_assign_stmt(BlockingAssignNode* assign, BoundProcess& bp) {
    if (!assign) return false;
        if (assign->stream_lhs) {
            execute_streaming_assign(assign->stream_lhs.get(), assign->rhs.get(), bp, false);
            return true;
        }

        if (assign->intra_delay > 0) {
            return true;
        }


        // FAST PATH: bound blocking assignment without bit-select or multi-target
        if (assign->is_bound && assign->cached_net_id != UINT32_MAX && !assign->bit_idx && assign->lhs_targets.size() == 1) {
            bool is_shadowed = false;
            if (!bp.active_wildcard_imports.empty() || !bp.active_explicit_imports.empty()) {
                is_shadowed = true;
            } else if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().lookup_local(assign->lhs_targets[0])) {
                is_shadowed = true;
            } else if (!bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (it->local_frame.get_var(assign->lhs_targets[0])) { is_shadowed = true; break; }
                }
            } else if (dynamic_cast<ClassNewNode*>(assign->rhs.get())) {
                is_shadowed = true;
            } else if (dynamic_cast<TaggedUnionExprNode*>(assign->rhs.get())) {
                is_shadowed = true;
            }
            if (!is_shadowed) {
                uint32_t target_id = assign->cached_net_id;
                if (!engine.netlist[target_id].has_procedural_assign) {
                    const PackedStructType* assign_target_st = nullptr;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
            if (!assign->lhs_targets.empty()) {
                std::string tname = assign->lhs_targets[0];
                LocalVar* local = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    local = expr_eval.get_context().lookup_local(tname);
                }
                if (!local && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        local = it->local_frame.get_var(tname);
                        if (local) break;
                    }
                }
                std::string type_name = local ? local->type_name : "";
                if (type_name.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, tname);
                    if (nid != (size_t)-1) {
                        type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(engine.netlist[nid].name)) type_name = engine.var_to_struct_type.at(engine.netlist[nid].name);
                            else if (engine.var_to_struct_type.count(tname)) type_name = engine.var_to_struct_type.at(tname);
                        }
                    }
                }
                if (type_name.empty()) {
                    std::string scoped_v = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                    if (engine.var_to_struct_type.count(scoped_v)) type_name = engine.var_to_struct_type.at(scoped_v);
                }
                if (!type_name.empty()) {
                    assign_target_st = expr_eval.find_struct_type(type_name, bp.scope);
                }
            }
        }
        LogicVal rhs_val = (assign_target_st && dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()))
            ? expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()), *assign_target_st, bp.scope)
            : eval_expr(assign->rhs.get(), bp.scope);
                    rhs_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, engine.netlist[target_id].width);
                    LogicVal old_v = engine.netlist[target_id].value;
                    LogicVal casted = (engine.netlist[target_id].type_name == "string" || rhs_val.is_string ||
                                       engine.netlist[target_id].type_name == "real" || engine.netlist[target_id].type_name == "shortreal")
                        ? rhs_val
                        : LogicOps::cast_width(rhs_val, engine.netlist[target_id].width, engine.netlist[target_id].is_signed && rhs_val.is_signed);
                    engine.netlist[target_id].set(casted);
                    if (target_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[target_id]) {
                            if (other_id != target_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(casted);
                            }
                        }
                    }
                    if (engine.netlist[target_id].value != old_v) {
                        engine.scheduler.notify_net_changed(target_id, &old_v);
                    }
                }
                return true;
            }
        }

        const PackedStructType* assign_target_st = nullptr;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
            if (!assign->lhs_targets.empty()) {
                std::string tname = assign->lhs_targets[0];
                LocalVar* local = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    local = expr_eval.get_context().lookup_local(tname);
                }
                if (!local && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        local = it->local_frame.get_var(tname);
                        if (local) break;
                    }
                }
                std::string type_name = local ? local->type_name : "";
                if (type_name.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, tname);
                    if (nid != (size_t)-1) {
                        type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(engine.netlist[nid].name)) type_name = engine.var_to_struct_type.at(engine.netlist[nid].name);
                            else if (engine.var_to_struct_type.count(tname)) type_name = engine.var_to_struct_type.at(tname);
                        }
                    }
                }
                if (type_name.empty()) {
                    std::string scoped_v = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                    if (engine.var_to_struct_type.count(scoped_v)) type_name = engine.var_to_struct_type.at(scoped_v);
                }
                if (!type_name.empty()) {
                    assign_target_st = expr_eval.find_struct_type(type_name, bp.scope);
                }
            }
        }
        LogicVal rhs_val = (assign_target_st && dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()))
            ? expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()), *assign_target_st, bp.scope)
            : eval_expr(assign->rhs.get(), bp.scope);

        if (rhs_val.is_tagged_union && !assign->lhs_targets.empty()) {
            std::string tname = assign->lhs_targets[0];
            LocalVar* local = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                local = expr_eval.get_context().lookup_local(tname);
            }
            if (!local && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    local = it->local_frame.get_var(tname);
                    if (local) break;
                }
            }
            std::string type_name = local ? local->type_name : "";
            uint32_t tw = local ? local->width : 0;
            if (type_name.empty()) {
                size_t nid = engine.get_net_id(bp.scope, tname);
                if (nid != (size_t)-1) {
                    type_name = engine.netlist[nid].type_name;
                    tw = engine.netlist[nid].width;
                }
            }
            rhs_val = pack_tagged_union_if_needed(rhs_val, type_name, tname, tw, bp.scope);
        }

        if (!assign->lhs_targets.empty()) {
            std::string target_name = assign->lhs_targets[0];
            auto colons = target_name.find("::");
            if (colons != std::string::npos) {
                std::string cls_type = target_name.substr(0, colons);
                std::string s_var = target_name.substr(colons + 2);
                engine.set_class_static_var(cls_type, s_var, rhs_val);
                return true;
            }
            std::string base_var = target_name;
            std::string member_name = "";
            auto dot_pos = target_name.find('.');
            if (dot_pos != std::string::npos) {
                size_t direct_nid = engine.get_net_id(bp.scope, target_name);
                if (direct_nid == (size_t)-1) {
                    base_var = target_name.substr(0, dot_pos);
                    member_name = target_name.substr(dot_pos + 1);
                }
            }
            if (!member_name.empty()) {
                size_t cb_id = engine.get_clocking_block_id(base_var, bp.scope);
                if (cb_id != (size_t)-1) {
                    auto& cb = engine.clocking_blocks[cb_id];
                    auto sig_it = cb.signals.find(member_name);
                    if (sig_it != cb.signals.end()) {
                        if (sig_it->second.direction == "input") {
                            throw std::runtime_error("[CAS-DTINPCIL] Attempted to drive input clocking block signal '" + member_name + "' per IEEE 1800-2023 section 14.16");
                        }
                        size_t target_net_id = sig_it->second.net_id;
                        if (target_net_id != (size_t)-1) {
                            LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                            uint64_t skew_ticks = sig_it->second.skew_ticks;
                            if (cb.fired_in_time_slot) {
                                if (skew_ticks == 0) {
                                    engine.scheduler.queue_nba(target_net_id, casted);
                                } else {
                                    uint64_t wake_time = engine.scheduler.get_sim_time() + skew_ticks;
                                    engine.scheduler.queue_delayed_nba(wake_time, target_net_id, casted);
                                }
                            } else {
                                cb.pending_drives.push_back({target_net_id, casted, skew_ticks});
                            }
                            return true;
                        }
                    }
                }
            }
        }

        if (assign->lhs_targets.size() > 1) {
            int shift = 0;
            for (int i = (int)assign->lhs_targets.size() - 1; i >= 0; --i) {
                std::string target_name = assign->lhs_targets[i];
                ExpressionNode* target_expr = (i < (int)assign->lhs_target_exprs.size()) ? assign->lhs_target_exprs[i].get() : nullptr;
                uint32_t slice_offset = 0;
                uint32_t slice_width = 0;
                bool is_sliced = false;

                if (auto inode = dynamic_cast<IndexSelectNode*>(target_expr)) {
                    target_name = inode->name;
                    if (inode->is_part_select) {
                        uint64_t msb = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t lsb = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)std::min(msb, lsb);
                        slice_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        is_sliced = true;
                    } else if (inode->is_plus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)base;
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->is_minus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)(base >= w ? (base - w + 1) : 0);
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->msb_expr) {
                        uint64_t b_idx = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)b_idx;
                        slice_width = 1;
                        is_sliced = true;
                    }
                }

                LocalVar* local = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    local = expr_eval.get_context().lookup_local(target_name);
                }
                if (!local && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        local = it->local_frame.get_var(target_name);
                        if (local) break;
                    }
                }
                if (local) {
                    uint32_t width = is_sliced ? slice_width : local->width;
                    LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                    if (is_sliced) {
                        local->value.deposit_slice(slice_offset, slice_width, piece);
                    } else {
                        local->value = piece;
                    }
                    if (local->type_name == "bit" || local->type_name == "int" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint") {
                        local->value.bval = 0;
                        if (!local->value.wide_bval.empty()) {
                            std::fill(local->value.wide_bval.begin(), local->value.wide_bval.end(), 0ULL);
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                    shift += width;
                } else {
                    size_t net_id = (size_t)-1;
                    for (const auto& kv : bp.active_explicit_imports) {
                        if (kv.first == target_name) {
                            std::string qname = kv.second.first + "::" + kv.second.second;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.active_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        net_id = engine.get_net_id(bp.scope, target_name);
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& kv : bp.module_explicit_imports) {
                            if (kv.first == target_name) {
                                std::string qname = kv.second.first + "::" + kv.second.second;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    break;
                                }
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.module_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id != (size_t)-1) {
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        uint32_t width = is_sliced ? slice_width : engine.netlist[target_id].width;
                        if (!engine.netlist[target_id].has_procedural_assign) {
                            LogicVal old_v = engine.netlist[target_id].value;
                            LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                            if (is_sliced) {
                                LogicVal new_v = old_v;
                                new_v.deposit_slice(slice_offset, slice_width, piece);
                                engine.netlist[target_id].set(new_v);
                            } else {
                                engine.netlist[target_id].set(piece);
                            }
                            if (target_id < engine.alias_members.size()) {
                                for (size_t other_id : engine.alias_members[target_id]) {
                                    if (other_id != target_id && other_id < engine.netlist.size()) {
                                        engine.netlist[other_id].set(engine.netlist[target_id].value);
                                    }
                                }
                            }
                            if (engine.netlist[target_id].value != old_v) {
                                engine.scheduler.notify_net_changed(target_id, &old_v);
                            }
                        }
                        shift += width;
                    } else {
                        shift += is_sliced ? slice_width : 32;
                    }
                }
            }
            return true;
        } else {
            std::string target_name = assign->lhs_targets[0];
            auto colons = target_name.find("::");
            if (colons != std::string::npos) {
                std::string cls_type = target_name.substr(0, colons);
                std::string s_var = target_name.substr(colons + 2);
                engine.set_class_static_var(cls_type, s_var, rhs_val);
                return true;
            }
            std::string base_var = target_name;
            std::string member_name = "";
            auto dot_pos = target_name.find('.');
            if (dot_pos != std::string::npos) {
                size_t direct_nid = engine.get_net_id(bp.scope, target_name);
                if (direct_nid == (size_t)-1) {
                    base_var = target_name.substr(0, dot_pos);
                    member_name = target_name.substr(dot_pos + 1);
                }
            }

            LocalVar* local = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                if (assign->bit_idx) {
                    LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                    if (!idx_v.is_unknown()) {
                        std::string elem_name = base_var + "[" + std::to_string(idx_v.aval) + "]";
                        local = expr_eval.get_context().lookup_local(elem_name);
                    }
                }
                if (!local) local = expr_eval.get_context().lookup_local(base_var);
            }
            if (!local && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (assign->bit_idx) {
                        LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            std::string elem_name = base_var + "[" + std::to_string(idx_v.aval) + "]";
                            local = it->local_frame.get_var(elem_name);
                            if (local) break;
                        }
                    }
                    local = it->local_frame.get_var(base_var);
                    if (local) break;
                }
            }

            if (auto new_node = dynamic_cast<ClassNewNode*>(assign->rhs.get())) {
                bool is_sem = (local && local->is_semaphore);
                if (!is_sem) {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_semaphore) is_sem = true;
                }
                if (!is_sem && engine.is_semaphore(target_name, bp.scope)) is_sem = true;
                if (!is_sem && new_node->class_type_name == "semaphore") is_sem = true;
                if (is_sem) {
                    int keys = 0;
                    if (!new_node->args.empty()) {
                        LogicVal kval = eval_expr(new_node->args[0].get(), bp.scope);
                        keys = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    auto sobj = engine.allocate_semaphore(keys);
                    sobj->name = target_name;
                    LogicVal handle_val(64, sobj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return true;
                }

                bool is_mbx = (local && local->is_mailbox);
                if (!is_mbx) {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_mailbox) is_mbx = true;
                }
                if (!is_mbx && engine.is_mailbox(target_name, bp.scope)) is_mbx = true;
                if (!is_mbx && new_node->class_type_name == "mailbox") is_mbx = true;
                if (is_mbx) {
                    int bound = 0;
                    if (!new_node->args.empty()) {
                        LogicVal bval = eval_expr(new_node->args[0].get(), bp.scope);
                        bound = bval.is_unknown() ? 0 : (int)bval.aval;
                    }
                    auto mobj = engine.allocate_mailbox(bound);
                    mobj->name = target_name;
                    LogicVal handle_val(64, mobj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return true;
                }

                std::string cg_type = "";
                if (local && local->is_covergroup_handle) {
                    cg_type = local->covergroup_type_name;
                } else {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                        cg_type = engine.get_covergroup_type(target_name, bp.scope);
                    }
                }
                if (!cg_type.empty()) {
                    auto inst = engine.allocate_covergroup_instance(cg_type, bp.scope, new_node->args, [&](ExpressionNode* e) {
                        return this->eval_expr(e, bp.scope);
                    });
                    LogicVal handle_val(64, inst->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return true;
                }
                std::string class_type = "";
                if (local && local->is_class_handle) {
                    class_type = local->class_type_name;
                } else if (!member_name.empty()) {
                    ClassObject* cl_parent = nullptr;
                    if (local && local->is_class_handle) {
                        cl_parent = engine.get_class_object(local->value.aval).get();
                    } else if (expr_eval.get_current_this()) {
                        cl_parent = expr_eval.get_current_this();
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, base_var);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            cl_parent = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                    if (cl_parent && cl_parent->class_def) {
                        if (const auto* mv = cl_parent->class_def->find_member_var(member_name)) {
                            if (mv->is_class_handle) {
                                class_type = mv->class_type_name;
                            }
                        }
                    }
                } else {
                    class_type = engine.get_class_type(target_name, bp.scope);
                }
                if (class_type.empty() && expr_eval.get_current_this() && expr_eval.get_current_this()->class_def) {
                    if (const auto* mv = expr_eval.get_current_this()->class_def->find_member_var(target_name)) {
                        if (mv->is_class_handle) {
                            class_type = mv->class_type_name;
                        }
                    }
                }
                if (class_type.empty() && !new_node->class_type_name.empty()) {
                    class_type = new_node->class_type_name;
                }
                if (!class_type.empty()) {
                    auto obj = engine.allocate_class_object(class_type);
                    bool is_shallow_copy = false;
                    if (new_node->is_shallow_copy && new_node->args.size() == 1 && new_node->arg_names.empty()) {
                        LogicVal arg_v = eval_expr(new_node->args[0].get(), bp.scope);
                        if (arg_v.aval == 0) {
                            throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: shallow copy of null class handle per IEEE 1800-2023 section 8.7");
                        }
                        auto src_obj = engine.get_class_object(arg_v.aval);
                        if (src_obj) {
                            obj->properties = src_obj->properties;
                            obj->dynamic_arrays = src_obj->dynamic_arrays;
                            obj->virtual_interfaces = src_obj->virtual_interfaces;
                            is_shallow_copy = true;
                        }
                    }
                    if (!is_shallow_copy) {
                        FunctionNode* ctor = obj->class_def ? obj->class_def->get_constructor() : nullptr;
                        if (ctor) {
                            size_t n_inputs = ctor->inputs.size();
                            size_t max_args = std::max(n_inputs, new_node->args.size());
                            std::vector<LogicVal> arg_vals;
                            for (size_t i = 0; i < max_args; ++i) {
                                if (i < new_node->args.size() && new_node->args[i]) {
                                    arg_vals.push_back(eval_expr(new_node->args[i].get(), bp.scope));
                                } else if (i < n_inputs && ctor->inputs[i].default_value) {
                                    arg_vals.push_back(eval_expr(ctor->inputs[i].default_value.get(), bp.scope));
                                } else {
                                    arg_vals.push_back(LogicVal::make_x(i < n_inputs && ctor->inputs[i].width > 0 ? ctor->inputs[i].width : 32));
                                }
                            }
                            LogicVal dummy;
                            expr_eval.eval_class_method(obj.get(), ctor, arg_vals, dummy);
                        }
                    }
                    LogicVal handle_val(64, obj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else if (!member_name.empty()) {
                        ClassObject* cl_parent = nullptr;
                        if (expr_eval.get_current_this()) cl_parent = expr_eval.get_current_this();
                        else {
                            size_t nid = engine.get_net_id(bp.scope, base_var);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                                cl_parent = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                        if (cl_parent) {
                            cl_parent->set_property(member_name, handle_val);
                        }
                    } else if (assign->bit_idx) {
                        ClassObject* cur_this = expr_eval.get_current_this();
                        if (cur_this) {
                            std::string prop_key = target_name;
                            if (assign->bit_idx) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx.get(), bp.scope).aval) + "]";
                            }
                            if (assign->bit_idx2) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx2.get(), bp.scope).aval) + "]";
                            }
                            for (const auto& ei : assign->extra_indices) {
                                if (ei) prop_key += "[" + std::to_string(eval_expr(ei.get(), bp.scope).aval) + "]";
                            }
                            cur_this->set_property(prop_key, handle_val);
                            return true;
                        }
                        std::string scoped_mem = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
                        if (engine.memory_map.find(scoped_mem) == engine.memory_map.end()) scoped_mem = target_name;
                if (engine.memory_map.find(scoped_mem) != engine.memory_map.end()) {
                            auto& mem = engine.memory_map.at(scoped_mem);
                            std::vector<ExpressionNode*> mem_indices;
                            if (assign->bit_idx) mem_indices.push_back(assign->bit_idx.get());
                            if (assign->bit_idx2) mem_indices.push_back(assign->bit_idx2.get());
                            for (const auto& ei : assign->extra_indices) if (ei) mem_indices.push_back(ei.get());

                            size_t U = (mem.unpacked_dims_count > 0) ? mem.unpacked_dims_count : 1;
                            size_t num_u = std::min(U, mem_indices.size());
                            uint32_t linear_addr = 0;
                            bool addr_unknown = false;
                            std::vector<uint32_t> u_strides(U, 1);
                            if (U <= 1) {
                                if (!mem_indices.empty()) {
                                    LogicVal iv = eval_expr(mem_indices[0], bp.scope);
                                    if (iv.is_unknown()) addr_unknown = true;
                                    else linear_addr = (uint32_t)mem.to_word_offset((int64_t)iv.aval);
                                }
                            } else {
                                for (int k = (int)U - 2; k >= 0; --k) {
                                    u_strides[k] = u_strides[k + 1] * (uint32_t)mem.dimensions[k + 1].size();
                                }
                                for (size_t d = 0; d < num_u; ++d) {
                                    LogicVal iv = eval_expr(mem_indices[d], bp.scope);
                                    if (iv.is_unknown()) { addr_unknown = true; break; }
                                    int64_t val = iv.is_signed ? iv.to_signed() : (int64_t)iv.aval;
                                    int64_t rel_idx = 0;
                                    if (d < mem.dimensions.size()) {
                                        const auto& dim = mem.dimensions[d];
                                        rel_idx = (dim.left <= dim.right) ? (val - dim.left) : (dim.left - val);
                                    }
                                    if (rel_idx < 0) rel_idx = 0;
                                    linear_addr += (uint32_t)rel_idx * u_strides[d];
                                }
                            }
                            if (!addr_unknown && linear_addr < mem.words.size()) {
                                mem.words[linear_addr] = handle_val; mem.change_counter++;
                            }
                        }
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return true;
                }
            }

            if (!member_name.empty()) {
                VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base_var, bp.scope, expr_eval.get_current_this(), &bp);
                if (vif.is_valid_vif) {
                    size_t target_net_id = engine.resolve_vif_net_id(vif, member_name);
                    if (target_net_id != (size_t)-1) {
                        LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                        engine.netlist[target_net_id].set(casted);
                        return true;
                    }
                }

                ClassObject* obj = nullptr;
                if (base_var == "this" || base_var == "super") {
                    obj = expr_eval.get_current_this();
                } else {
                    LocalVar* h_local = nullptr;
                    if (expr_eval.get_context().has_active_frame()) h_local = expr_eval.get_context().lookup_local(base_var);
                    if (!h_local && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            h_local = it->local_frame.get_var(base_var);
                            if (h_local) break;
                        }
                    }
                    if (h_local && !member_name.empty()) {
                        const PackedStructType* st = expr_eval.find_struct_type_by_member(h_local->type_name, member_name, h_local->width, bp.scope);
                        if (!st) st = expr_eval.find_struct_type_by_member("", member_name, h_local->width, bp.scope);
                        if (!st) st = expr_eval.find_struct_type(h_local->type_name, bp.scope);
                        if (st) {
                            const StructMember* sm = st->get_member(member_name);
                            if (sm) {
                                LogicVal ext_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, sm->width);
                                h_local->value.deposit_slice(sm->offset, sm->width, ext_val);
                                return true;
                            }
                        }
                    }
                    if (h_local && h_local->is_class_handle) {
                        obj = engine.get_class_object(h_local->value.aval).get();
                        if (!obj) {
                            std::string ctype = h_local->class_type_name;
                            auto it_cls = engine.class_defs.find(ctype);
                            if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                                engine.set_class_static_var(ctype, member_name, rhs_val);
                                return true;
                            }
                            throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle per IEEE 1800-2023 section 8.4");
                        }
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, base_var);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            if (!obj) {
                                std::string ctype = engine.netlist[nid].type_name;
                                auto it_cls = engine.class_defs.find(ctype);
                                if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                                    engine.set_class_static_var(ctype, member_name, rhs_val);
                                    return true;
                                }
                                throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle per IEEE 1800-2023 section 8.4");
                            }
                        }
                    }
                }
                if (obj) {
                    if (obj->class_def && obj->class_def->has_static_member(member_name)) {
                        engine.set_class_static_var(obj->class_type_name, member_name, rhs_val);
                        return true;
                    }
                    if (engine.is_virtual_interface_handle(rhs_val.aval)) {
                        obj->set_virtual_interface(member_name, engine.get_vif_handle(rhs_val.aval));
                    }
                    bool is_da = obj->has_dynamic_array(member_name);
                    if (!is_da && obj->class_def) {
                        if (const auto* mv = obj->class_def->find_member_var(member_name)) {
                            if (mv->is_dynamic_array) is_da = true;
                        }
                    }
                    if (!is_da && dynamic_cast<NewArrayNode*>(assign->rhs.get())) {
                        is_da = true;
                    }
                    if (is_da) {
                        // Fall through to dynamic array handling below
                    } else {
                        obj->set_property(member_name, rhs_val);
                        return true;
                    }
                }
            }

            if (member_name.empty()) {
                if (local && (local->is_virtual_interface || (local->type_name.rfind("virtual", 0) == 0))) {
                    local->is_virtual_interface = true;
                    local->value = rhs_val;
                    local->vif_handle = rhs_val.aval;
                    return true;
                }
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_virtual_interface(base_var)) {
                    expr_eval.get_current_this()->set_property(base_var, rhs_val);
                    if (engine.is_virtual_interface_handle(rhs_val.aval)) {
                        expr_eval.get_current_this()->set_virtual_interface(base_var, engine.get_vif_handle(rhs_val.aval));
                    }
                    return true;
                }
            }

            if (member_name.empty() && !local) {
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->class_def && expr_eval.get_current_this()->class_def->has_static_member(base_var)) {
                    engine.set_class_static_var(expr_eval.get_current_this()->class_type_name, base_var, rhs_val);
                    return true;
                }
                if (expr_eval.get_current_class_def() && expr_eval.get_current_class_def()->has_static_member(base_var)) {
                    std::string cname = !expr_eval.get_current_class_type().empty() ? expr_eval.get_current_class_type() : expr_eval.get_current_class_def()->name;
                    engine.set_class_static_var(cname, base_var, rhs_val);
                    return true;
                }
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(base_var)) {
                    // fall through to dynamic array handling below
                } else if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_property(base_var)) {
                    if (assign->bit_idx) {
                        if (expr_eval.get_current_this()->class_def) {
                            const auto* mv = expr_eval.get_current_this()->class_def->find_member_var(base_var);
                            if (mv && !mv->unpacked_dimensions.empty()) {
                                std::string prop_key = base_var;
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx.get(), bp.scope).aval) + "]";
                                if (assign->bit_idx2) {
                                    prop_key += "[" + std::to_string(eval_expr(assign->bit_idx2.get(), bp.scope).aval) + "]";
                                }
                                for (const auto& ei : assign->extra_indices) {
                                    if (ei) prop_key += "[" + std::to_string(eval_expr(ei.get(), bp.scope).aval) + "]";
                                }
                                expr_eval.get_current_this()->set_property(prop_key, rhs_val);
                                return true;
                            } else if (mv) {
                                LogicVal cur = expr_eval.get_current_this()->get_property(base_var);
                                LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    if (assign->bit_lsb) {
                                        LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                                        if (assign->is_plus_colon) {
                                            lsb = msb_val.aval;
                                            slice_w = lsb_val.aval;
                                        } else if (assign->is_minus_colon) {
                                            slice_w = lsb_val.aval;
                                            lsb = (msb_val.aval >= slice_w - 1) ? (msb_val.aval - (slice_w - 1)) : 0;
                                        } else {
                                            msb = msb_val.aval;
                                            lsb = lsb_val.aval;
                                            if (msb < lsb) std::swap(msb, lsb);
                                            slice_w = msb - lsb + 1;
                                        }
                                    } else {
                                        lsb = msb_val.aval;
                                        slice_w = 1;
                                    }
                                    cur.deposit_slice(lsb, slice_w, rhs_val);
                                    expr_eval.get_current_this()->set_property(base_var, cur);
                                    return true;
                                }
                            }
                        }
                    } else {
                        expr_eval.get_current_this()->set_property(base_var, rhs_val);
                        return true;
                    }
                }
            }

            if (local) {
                if (!member_name.empty()) {
                    const PackedStructType* st = expr_eval.find_struct_type_by_member(local->type_name, member_name, local->width, bp.scope);
                    if (st) {
                        const StructMember* sm = st->get_member(member_name);
                        if (sm) {
                            LogicVal ext_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, sm->width);
                            local->value.deposit_slice(sm->offset, sm->width, ext_val);
                            return true;
                        }
                    }
                    return true;
                }
                if (local->is_associative_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (local->assoc_array_data.is_string_key) {
                                local->assoc_array_data.set(idx_val.to_ascii_string(), rhs_val);
                            } else {
                                uint64_t key = idx_val.aval;
                                if (local->assoc_array_data.key_width < 64 && local->assoc_array_data.key_width > 0) {
                                    key &= ((1ULL << local->assoc_array_data.key_width) - 1);
                                }
                                local->assoc_array_data.set(key, rhs_val);
                            }
                        }
                        return true;
                    } else if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    local->assoc_array_data.has_default_val = true;
                                    local->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                        return true;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        AssociativeArrayObject* src_assoc = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_associative_array) src_assoc = &loc->assoc_array_data;
                        }
                        if (!src_assoc && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_associative_array) {
                                    src_assoc = &loc->assoc_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_assoc) src_assoc = engine.get_assoc_array(src_id->name, bp.scope);
                        if (src_assoc) {
                            local->assoc_array_data.elements = src_assoc->elements;
                            local->assoc_array_data.str_elements = src_assoc->str_elements;
                            return true;
                        }
                    }
                }
                if (local->is_queue) {
                    if (assign->bit_idx) {
                        expr_eval.queue_dollar_stack.push_back((int64_t)local->queue_data.size() - 1);
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        expr_eval.queue_dollar_stack.pop_back();
                        if (!idx_val.is_unknown()) {
                            int64_t idx = idx_val.to_signed();
                            local->queue_data.set_elem(idx, rhs_val);
                        }
                        return true;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        local->queue_data.elements.clear();
                        for (const auto& el : elems) {
                            if (local->queue_data.max_bound >= 0 && (int64_t)local->queue_data.elements.size() > local->queue_data.max_bound) break;
                            local->queue_data.elements.push_back(local->queue_data.cast_elem(el));
                        }
                        return true;
                    }
                }
                if (local->is_dynamic_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            local->dyn_array_data.set_elem(idx, rhs_val);
                        }
                        return true;
                    } else if (auto new_arr = dynamic_cast<NewArrayNode*>(assign->rhs.get())) {
                        LogicVal sz_val = eval_expr(new_arr->size_expr.get(), bp.scope);
                        int64_t sz = sz_val.is_unknown() ? 0 : (int64_t)sz_val.aval;
                        if (sz < 0) sz = 0;
                        if (new_arr->copy_source_expr) {
                            DynamicArrayObject* src_da = nullptr;
                            if (auto src_id = dynamic_cast<IdentifierNode*>(new_arr->copy_source_expr.get())) {
                                if (expr_eval.get_context().has_active_frame()) {
                                    LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                                    if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                                }
                                if (!src_da && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* loc = it->local_frame.get_var(src_id->name);
                                        if (loc && loc->is_dynamic_array) {
                                            src_da = &loc->dyn_array_data;
                                            break;
                                        }
                                    }
                                }
                                if (!src_da) {
                                    src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                                }
                            }
                            if (src_da) {
                                local->dyn_array_data.resize_and_copy((size_t)sz, *src_da);
                            } else if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                                local->dyn_array_data.allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                    local->dyn_array_data.set_elem(i, eval_expr(uc->elements[i].get(), bp.scope));
                                }
                            } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                                local->dyn_array_data.allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                    local->dyn_array_data.set_elem(i, eval_expr(cat->elements[i].get(), bp.scope));
                                }
                            } else {
                                local->dyn_array_data.allocate((size_t)sz);
                                LogicVal init_val = eval_expr(new_arr->copy_source_expr.get(), bp.scope);
                                for (size_t i = 0; i < (size_t)sz; ++i) {
                                    local->dyn_array_data.set_elem(i, init_val);
                                }
                            }
                        } else {
                            local->dyn_array_data.allocate((size_t)sz);
                        }
                        return true;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                        }
                        if (!src_da && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_dynamic_array) {
                                    src_da = &loc->dyn_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_da) {
                            src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                        }
                        if (src_da) {
                            local->dyn_array_data.resize_and_copy(src_da->size(), *src_da);
                            return true;
                        }
                    } else if (auto src_ma = dynamic_cast<MemberAccessNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        ClassObject* src_cl = nullptr;
                        if (src_ma->var_name == "this" && expr_eval.get_current_this()) {
                            src_cl = expr_eval.get_current_this();
                        }
                        if (!src_cl && expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_ma->var_name);
                            if (loc && loc->is_class_handle && loc->value.aval != 0) {
                                src_cl = engine.get_class_object(loc->value.aval).get();
                            }
                        }
                        if (!src_cl && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_ma->var_name);
                                if (loc && loc->is_class_handle && loc->value.aval != 0) {
                                    src_cl = engine.get_class_object(loc->value.aval).get();
                                    break;
                                }
                            }
                        }
                        if (!src_cl) {
                            size_t nid = engine.get_net_id(bp.scope, src_ma->var_name);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                                src_cl = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                        if (src_cl && src_cl->has_dynamic_array(src_ma->member_name)) {
                            src_da = src_cl->get_dynamic_array(src_ma->member_name);
                        }
                        if (src_da) {
                            local->dyn_array_data.resize_and_copy(src_da->size(), *src_da);
                            return true;
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<MethodCallNode*>(assign->rhs.get()) || dynamic_cast<FunctionCallNode*>(assign->rhs.get()) || dynamic_cast<IndexSelectNode*>(assign->rhs.get()) || dynamic_cast<IdentifierNode*>(assign->rhs.get()) || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            uint32_t ew = local->dyn_array_data.elem_width;
                            bool is_s = local->dyn_array_data.is_signed;
                            for (auto& el : elems) {
                                if (!el.is_string) {
                                    el = LogicOps::cast_width(el, ew, is_s);
                                }
                            }
                            local->dyn_array_data.elements = std::move(elems);
                            local->dyn_array_data.storage = nullptr;
                            return true;
                        }
                    }
                } else if (local->is_unpacked_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            int64_t rel_idx = idx - local->arr_start_idx;
                            if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                                if (assign->bit_idx2) {
                                    LogicVal msb_val = eval_expr(assign->bit_idx2.get(), bp.scope);
                                    if (!msb_val.is_unknown()) {
                                        uint32_t msb = 0, lsb = 0, slice_w = 0;
                                        if (assign->bit_lsb2) {
                                            LogicVal lsb_val = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                            if (assign->is_plus_colon2) {
                                                lsb = msb_val.aval;
                                                slice_w = lsb_val.aval;
                                                msb = lsb + slice_w - 1;
                                            } else if (assign->is_minus_colon2) {
                                                slice_w = lsb_val.aval;
                                                msb = msb_val.aval;
                                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                            } else {
                                                msb = msb_val.aval;
                                                lsb = lsb_val.aval;
                                                if (msb < lsb) std::swap(msb, lsb);
                                                slice_w = msb - lsb + 1;
                                            }
                                        } else {
                                            lsb = msb_val.aval;
                                            slice_w = 1;
                                            msb = lsb;
                                        }
                                        local->unpacked_elements[rel_idx].deposit_slice(lsb, slice_w, rhs_val);
                                    }
                                } else {
                                    local->unpacked_elements[rel_idx] = LogicOps::cast_width(rhs_val, local->elem_width, local->is_signed);
                                }
                            }
                            std::string elem_vname = base_var + "[" + std::to_string(idx) + "]";
                            if (expr_eval.get_context().has_active_frame()) {
                                LocalVar* elem_lv = expr_eval.get_context().lookup_local(elem_vname);
                                if (elem_lv) elem_lv->value = rhs_val;
                            }
                            if (!bp.call_stack.empty()) {
                                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                    LocalVar* elem_lv = it->local_frame.get_var(elem_vname);
                                    if (elem_lv) { elem_lv->value = rhs_val; break; }
                                }
                            }
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            if (elems.size() != local->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(local->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                                local->unpacked_elements[i] = LogicOps::cast_width(elems[i], local->elem_width, local->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                                uint32_t ew = local->elem_width;
                                uint32_t shift = (uint32_t)((local->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (rhs_val.aval >> shift) & mask;
                                uint64_t b = (rhs_val.bval >> shift) & mask;
                                local->unpacked_elements[i] = LogicVal(ew, a, b, local->is_signed);
                            }
                        }
                        local->value = rhs_val;
                    }
                    return true;
                } else if (assign->bit_idx && !local->is_class_handle) {
                    std::string bop = "";
                    if (assign->op != "=" && !assign->op.empty()) {
                        bop = assign->op;
                        if (bop.back() == '=') bop.pop_back();
                    }
                    if (assign->bit_lsb) {
                        LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                        if (!msb_val.is_unknown() && !lsb_val.is_unknown()) {
                            uint32_t msb = 0, lsb = 0, slice_w = 0;
                            if (assign->is_plus_colon) {
                                lsb = msb_val.aval;
                                slice_w = lsb_val.aval;
                                if (slice_w == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6");
                                msb = lsb + slice_w - 1;
                            } else if (assign->is_minus_colon) {
                                slice_w = lsb_val.aval;
                                if (slice_w == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6");
                                msb = msb_val.aval;
                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                            } else {
                                msb = msb_val.aval;
                                lsb = lsb_val.aval;
                                if (msb < lsb) std::swap(msb, lsb);
                                slice_w = msb - lsb + 1;
                            }
                            if (!bop.empty()) {
                                LogicVal cur_slice = local->value.extract_slice(lsb, slice_w);
                                rhs_val = expr_eval.eval_binary_op(bop, cur_slice, rhs_val);
                            }
                            local->value.deposit_slice(lsb, slice_w, rhs_val);
                        }
                    } else {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (local->value.is_string || local->type_name == "string") {
                                int64_t s_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                if (s_idx >= 0 && (size_t)s_idx < local->value.str_val.size()) {
                                    char ch = (char)(rhs_val.aval & 0xFF);
                                if (ch != 0) {
                                    local->value.str_val[s_idx] = ch;
                                }
                                }
                            } else {
                                if (!bop.empty()) {
                                    LogicVal cur_slice = local->value.extract_slice(idx_val.aval, 1);
                                    rhs_val = expr_eval.eval_binary_op(bop, cur_slice, rhs_val);
                                }
                                local->value.deposit_slice(idx_val.aval, 1, rhs_val);
                            }
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                } else {
                    if (local->is_class_handle) {
                        if (rhs_val.aval != 0) {
                            auto rhs_obj = engine.get_class_object(rhs_val.aval);
                            if (rhs_obj && !rhs_obj->is_instance_of(local->class_type_name)) {
                                throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + local->class_type_name + "' per IEEE 1800-2023 section 8.26");
                            }
                        }
                        if (local->value != rhs_val) {
                            local->value = rhs_val;
                            local->change_counter++;
                        }
                    } else if (local->type_name == "string" || local->type_name == "string_t" || rhs_val.is_string) {
                        if (local->value != rhs_val) {
                            local->value = rhs_val;
                            local->change_counter++;
                        }
                    } else if (local->type_name == "real" || local->type_name == "shortreal" || local->type_name == "real_t" || local->type_name == "shortreal_t" || rhs_val.is_real) {
                        LogicVal rv = LogicVal::make_real(rhs_val.to_real());
                        if (local->value != rv) {
                            local->value = rv;
                            local->change_counter++;
                        }
                    } else {
                        LogicVal cv = LogicOps::cast_width(rhs_val, local->width, local->is_signed);
                        if ((local->is_2state || local->type_name == "bit" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint" || local->type_name == "int") && !rhs_val.is_queue_empty_pop) {
                            cv.coerce_to_2state();
                        }
                        if (local->value != cv) {
                            local->value = cv;
                            local->change_counter++;
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                }
                } else {
                    exec_blocking_assign_net_target(assign, bp, target_name, base_var, member_name, rhs_val);
                }
            }
        return true;
}
