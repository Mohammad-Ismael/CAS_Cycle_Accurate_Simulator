#include "evaluator_internal.hpp"

bool Evaluator::exec_assignment_stmt(StatementNode* stmt, BoundProcess& bp) {
    if (exec_mem_proc_assign_stmt(stmt, bp)) return true;
    if (auto assign = dynamic_cast<BlockingAssignNode*>(stmt)) {
        return exec_blocking_assign_stmt(assign, bp);
    }
    if (auto nassign = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        if (nassign->stream_lhs) {
            execute_streaming_assign(nassign->stream_lhs.get(), nassign->rhs.get(), bp, true);
            return true;
        }

        if (nassign->lhs_targets.size() > 1) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            int shift = 0;
            for (int i = (int)nassign->lhs_targets.size() - 1; i >= 0; --i) {
                std::string target_name = nassign->lhs_targets[i];
                ExpressionNode* target_expr = (i < (int)nassign->lhs_target_exprs.size()) ? nassign->lhs_target_exprs[i].get() : nullptr;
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
                            LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                            LogicVal casted = (engine.netlist[target_id].type_name == "string" || piece.is_string ||
                                               engine.netlist[target_id].type_name == "real" || engine.netlist[target_id].type_name == "shortreal")
                                ? piece
                                : LogicOps::cast_width(piece, width, engine.netlist[target_id].is_signed && piece.is_signed);
                            if (nassign->has_intra_event) {
                                size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);
                                if (trig_net_id != (size_t)-1) {
                                    engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, target_id, casted);
                                }
                            } else if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba(wake_time, target_id, casted, slice_offset, slice_width, is_sliced);
                            } else {
                                engine.scheduler.queue_nba(target_id, casted, slice_offset, slice_width, is_sliced);
                            }
                        }
                        shift += width;
                    } else {
                        shift += is_sliced ? slice_width : 32;
                    }
                }
            }
            return true;
        }

        // FAST PATH: bound non-blocking assignment without bit-select, intra-event, or delay
        if (nassign->is_bound && nassign->cached_net_id != UINT32_MAX && !nassign->bit_idx && !nassign->has_intra_event && nassign->intra_delay == 0) {
            bool is_shadowed = false;
            if (!bp.active_wildcard_imports.empty() || !bp.active_explicit_imports.empty()) {
                is_shadowed = true;
            } else if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().lookup_local(nassign->target)) {
                is_shadowed = true;
            } else if (!bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (it->local_frame.get_var(nassign->target)) { is_shadowed = true; break; }
                }
            } else if (dynamic_cast<TaggedUnionExprNode*>(nassign->rhs.get())) {
                is_shadowed = true;
            }
            if (!is_shadowed) {
                uint32_t net_id = nassign->cached_net_id;
                if (!engine.netlist[net_id].has_procedural_assign) {
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    LogicVal casted = (engine.netlist[net_id].type_name == "string" || rhs_val.is_string ||
                                       engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                        ? rhs_val
                        : LogicOps::cast_width(rhs_val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed && rhs_val.is_signed);
                    engine.scheduler.queue_nba(net_id, casted);
                }
                return true;
            }
        }

        std::string target_name = nassign->target;
        std::string base_var = target_name;
        std::string member_name = "";
        auto dot_pos = target_name.rfind('.');
        if (dot_pos != std::string::npos) {
            base_var = target_name.substr(0, dot_pos);
            member_name = target_name.substr(dot_pos + 1);
        }

        if (!member_name.empty()) {
            VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base_var, bp.scope, expr_eval.get_current_this(), &bp);
            if (vif.is_valid_vif) {
                size_t target_net_id = engine.resolve_vif_net_id(vif, member_name);
                if (target_net_id != (size_t)-1) {
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                    engine.scheduler.queue_nba(target_net_id, casted);
                    return true;
                }
            }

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
                        LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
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

        LocalVar* local = nullptr;
        if (expr_eval.get_context().has_active_frame()) {
            local = expr_eval.get_context().lookup_local(base_var);
        }
        if (!local && !bp.call_stack.empty()) {
            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                local = it->local_frame.get_var(base_var);
                if (local) break;
            }
        }
        if (local) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (rhs_val.is_tagged_union) {
                rhs_val = pack_tagged_union_if_needed(rhs_val, local->type_name, base_var, local->width, bp.scope);
            }
            if (local->is_dynamic_array) {
                std::vector<LogicVal> elems;
                if (rhs_val.is_unpacked) {
                    elems = rhs_val.unpacked_elements;
                } else {
                    elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                }
                uint32_t ew = local->dyn_array_data.elem_width;
                bool is_s = local->dyn_array_data.is_signed;
                for (auto& el : elems) el = LogicOps::cast_width(el, ew, is_s);
                local->dyn_array_data.elements = std::move(elems);
                return true;
            }
            if (local->is_unpacked_array) {
                if (nassign->bit_idx) {
                    LogicVal idx_val = eval_expr(nassign->bit_idx.get(), bp.scope);
                    if (!idx_val.is_unknown()) {
                        int64_t idx = (int64_t)idx_val.aval;
                        int64_t rel_idx = idx - local->arr_start_idx;
                        if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                            if (nassign->bit_idx2) {
                                LogicVal msb_val = eval_expr(nassign->bit_idx2.get(), bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    if (nassign->bit_lsb2) {
                                        LogicVal lsb_val = eval_expr(nassign->bit_lsb2.get(), bp.scope);
                                        if (nassign->is_plus_colon2) {
                                            lsb = msb_val.aval;
                                            slice_w = lsb_val.aval;
                                            msb = lsb + slice_w - 1;
                                        } else if (nassign->is_minus_colon2) {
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
                    }
                    return true;
                }
                if (auto ucat = dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get())) {
                    bool has_def = false;
                    LogicVal def_v;
                    for (const auto& el : ucat->elements) {
                        if (auto pm = dynamic_cast<PatternMemberNode*>(el.get())) {
                            if (pm->member_name == "default") {
                                has_def = true;
                                def_v = eval_expr(pm->value.get(), bp.scope);
                                break;
                            }
                        }
                    }
                    if (has_def) {
                        for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                            local->unpacked_elements[i] = LogicOps::cast_width(def_v, local->elem_width, local->is_signed);
                        }
                        local->value = rhs_val;
                        return true;
                    }
                }
                std::vector<LogicVal> elems;
                if (rhs_val.is_unpacked) {
                    elems = rhs_val.unpacked_elements;
                } else {
                    elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                }
                if (elems.size() != local->unpacked_elements.size()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                        std::to_string(elems.size()) + ") does not match target array size (" +
                        std::to_string(local->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                }
                for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                    local->unpacked_elements[i] = LogicOps::cast_width(elems[i], local->elem_width, local->is_signed);
                }
                local->value = rhs_val;
                return true;
            }
            if (!member_name.empty()) {
                const PackedStructType* st = expr_eval.find_struct_type_by_member(local->type_name, member_name, local->width, bp.scope);
                if (st) {
                    const StructMember* sm = st->get_member(member_name);
                    if (sm) {
                        LogicVal ext_val = extend_unsized_literal_if_needed(nassign->rhs.get(), rhs_val, sm->width);
                        local->value.deposit_slice(sm->offset, sm->width, ext_val);
                        return true;
                    }
                }
                return true;
            }
            if (local->is_class_handle && rhs_val.aval != 0) {
                auto rhs_obj = engine.get_class_object(rhs_val.aval);
                if (rhs_obj && !rhs_obj->is_instance_of(local->class_type_name)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + local->class_type_name + "' per IEEE 1800-2023 section 8.26");
                }
            }
            if (local->type_name == "string" || local->type_name == "string_t" || rhs_val.is_string) {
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
            return true;
        }

        DynamicArrayObject* da_nba = engine.get_dynamic_array(target_name, bp.scope);
        if (da_nba) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            std::vector<LogicVal> elems;
            if (rhs_val.is_unpacked) {
                elems = rhs_val.unpacked_elements;
            } else {
                elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
            }
            uint32_t ew = da_nba->elem_width;
            bool is_s = da_nba->is_signed;
            for (auto& el : elems) el = LogicOps::cast_width(el, ew, is_s);
            da_nba->elements = std::move(elems);
            return true;
        }

        std::string scoped_mem_nba = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
        if (engine.memory_map.find(scoped_mem_nba) == engine.memory_map.end() &&
            engine.net_map.find(scoped_mem_nba) == engine.net_map.end()) {
            std::string cur_s = bp.scope;
            while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + target_name) == engine.memory_map.end()) {
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
            if (!cur_s.empty()) scoped_mem_nba = cur_s + "." + target_name;
            else if (engine.memory_map.find(target_name) != engine.memory_map.end()) {
                scoped_mem_nba = target_name;
            }
        }
        if (engine.memory_map.find(scoped_mem_nba) != engine.memory_map.end()) {
            auto& mem = engine.memory_map.at(scoped_mem_nba);
            std::vector<ExpressionNode*> mem_indices;
            if (nassign->bit_idx) mem_indices.push_back(nassign->bit_idx.get());
            if (nassign->bit_idx2) mem_indices.push_back(nassign->bit_idx2.get());
            for (const auto& ei : nassign->extra_indices) if (ei) mem_indices.push_back(ei.get());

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

            if (!mem_indices.empty()) {
                if (!addr_unknown) {
                    int64_t addr = (int64_t)linear_addr;
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    if (mem_indices.size() > U) {
                        ExpressionNode* bit_sel_expr = mem_indices[U];
                        LogicVal msb_val = eval_expr(bit_sel_expr, bp.scope);
                        if (!msb_val.is_unknown()) {
                            uint32_t msb = 0, lsb = 0, slice_w = 0;
                            ExpressionNode* lsb_node = (U == 1) ? nassign->bit_lsb2.get() : nullptr;
                            bool plus_c = (U == 1) ? nassign->is_plus_colon2 : false;
                            bool minus_c = (U == 1) ? nassign->is_minus_colon2 : false;
                            if (lsb_node) {
                                LogicVal lsb_val = eval_expr(lsb_node, bp.scope);
                                if (plus_c) {
                                    lsb = msb_val.aval;
                                    slice_w = lsb_val.aval;
                                    msb = lsb + slice_w - 1;
                                } else if (minus_c) {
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
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, addr, rhs_val, lsb, slice_w, true);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, addr, rhs_val, lsb, slice_w, true);
                            }
                        }
                    } else if (nassign->bit_lsb && U <= 1) {
                        std::vector<int64_t> lhs_indices;
                        if (nassign->is_plus_colon) {
                            int64_t base = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t width = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : 1;
                            for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base + i);
                        } else if (nassign->is_minus_colon) {
                            int64_t base = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t width = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : 1;
                            for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base - i);
                        } else {
                            int64_t msb = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t lsb = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : msb;
                            if (msb >= lsb) {
                                for (int64_t i = msb; i >= lsb; --i) lhs_indices.push_back(i);
                            } else {
                                for (int64_t i = msb; i <= lsb; ++i) lhs_indices.push_back(i);
                            }
                        }
                        std::vector<LogicVal> src_elems;
                        if (rhs_val.is_unpacked) {
                            src_elems = rhs_val.unpacked_elements;
                        } else {
                            src_elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                        }
                        for (size_t k = 0; k < lhs_indices.size() && k < src_elems.size(); ++k) {
                            int64_t lhs_idx = lhs_indices[k];
                            int64_t target_addr = (int64_t)mem.to_word_offset(lhs_idx);
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, target_addr, src_elems[k]);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, target_addr, src_elems[k]);
                            }
                        }
                    } else if (num_u < U && mem_indices.size() == num_u) {
                        std::vector<LogicVal> src_elems;
                        if (rhs_val.is_unpacked) {
                            src_elems = rhs_val.unpacked_elements;
                        } else {
                            src_elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                        }
                        uint32_t subarray_len = (num_u > 0) ? u_strides[num_u - 1] : (uint32_t)mem.words.size();
                        for (size_t k = 0; k < subarray_len && k < src_elems.size(); ++k) {
                            int64_t target_addr = (int64_t)(linear_addr + k);
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, target_addr, src_elems[k]);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, target_addr, src_elems[k]);
                            }
                        }
                    } else {
                        if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, addr, rhs_val);
                        } else {
                            engine.scheduler.queue_nba_mem(scoped_mem_nba, addr, rhs_val);
                        }
                    }
                }
                return true;
            }
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get())) {
                bool has_def = false;
                LogicVal def_v;
                for (const auto& el : ucat->elements) {
                    if (auto pm = dynamic_cast<PatternMemberNode*>(el.get())) {
                        if (pm->member_name == "default") {
                            has_def = true;
                            def_v = eval_expr(pm->value.get(), bp.scope);
                            break;
                        }
                    }
                }
                if (has_def) {
                    LogicVal w = LogicOps::cast_width(def_v, mem.word_width, false);
                    for (size_t i = 0; i < mem.depth; ++i) {
                        if (nassign->intra_delay > 0) {
                            engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, i, w);
                        } else {
                            engine.scheduler.queue_nba_mem(scoped_mem_nba, i, w);
                        }
                    }
                    return true;
                }
            }
            std::vector<LogicVal> elems;
            if (rhs_val.is_unpacked) {
                elems = rhs_val.unpacked_elements;
            } else {
                elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
            }
            if (elems.empty() || (!rhs_val.is_unpacked && !dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get()) && !dynamic_cast<ConcatNode*>(nassign->rhs.get()) && !dynamic_cast<ReplicateNode*>(nassign->rhs.get()))) {
                if (mem.depth == 1) {
                    LogicVal w = LogicOps::cast_width(rhs_val, mem.word_width, false);
                    if (nassign->intra_delay > 0) {
                        engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, 0, w);
                    } else {
                        engine.scheduler.queue_nba_mem(scoped_mem_nba, 0, w);
                    }
                    return true;
                }
            }
            if (elems.size() != mem.depth) {
                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                    std::to_string(elems.size()) + ") does not match target array size (" +
                    std::to_string(mem.depth) + ") per IEEE 1800-2023 section 10.10");
            }
            for (size_t i = 0; i < mem.depth; ++i) {
                LogicVal w = LogicOps::cast_width(elems[i], mem.word_width, false);
                if (nassign->intra_delay > 0) {
                    engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, i, w);
                } else {
                    engine.scheduler.queue_nba_mem(scoped_mem_nba, i, w);
                }
            }
            return true;
        }

        std::string scoped_full = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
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
        bool is_member = false;
        if (net_id == (size_t)-1 && !member_name.empty()) {
            net_id = engine.get_net_id(bp.scope, base_var);
            if (net_id != (size_t)-1) {
                is_member = true;
            } else {
                std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                if (engine.net_map.find(scoped_base) != engine.net_map.end()) {
                    net_id = engine.net_map.at(scoped_base);
                    is_member = true;
                } else if (engine.net_map.find(base_var) != engine.net_map.end()) {
                    net_id = engine.net_map.at(base_var);
                    is_member = true;
                } else {
                    for (const auto& pkg : bp.active_wildcard_imports) {
                        std::string qname = pkg + "::" + base_var;
                        if (engine.net_map.count(qname)) {
                            net_id = engine.net_map.at(qname);
                            is_member = true;
                            break;
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& kv : bp.active_explicit_imports) {
                            if (kv.first == base_var) {
                                std::string qname = kv.second.first + "::" + kv.second.second;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    is_member = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        if (net_id != (size_t)-1) {
            if (engine.netlist[net_id].has_procedural_assign) return true;
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (rhs_val.is_tagged_union) {
                rhs_val = pack_tagged_union_if_needed(rhs_val, engine.netlist[net_id].type_name, target_name, engine.netlist[net_id].width, bp.scope);
            }

            if (is_member) {
                std::string type_name = engine.netlist[net_id].type_name;
                if (type_name.empty()) {
                    std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                    if (engine.var_to_struct_type.find(scoped_base) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(scoped_base);
                    } else if (engine.var_to_struct_type.find(base_var) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(base_var);
                    } else if (engine.var_to_struct_type.find(engine.netlist[net_id].name) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(engine.netlist[net_id].name);
                    }
                }
                const PackedStructType* st = expr_eval.find_struct_type_by_member(type_name, member_name, engine.netlist[net_id].width, bp.scope);
                if (st) {
                    const StructMember* sm = st->get_member(member_name);
                    if (sm) {
                        LogicVal casted = LogicOps::cast_width(rhs_val, sm->width, sm->is_signed);
                        if (nassign->has_intra_event) {
                            size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);

                            if (trig_net_id != (size_t)-1) {
                                engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, net_id, casted, sm->offset, sm->width, true);
                            }
                        } else if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, net_id, casted, sm->offset, sm->width, true);
                        } else {
                            engine.scheduler.queue_nba(net_id, casted, sm->offset, sm->width, true);
                        }
                        return true;
                    }
                }
                return true;
            }

            if (nassign->bit_idx) {
                uint32_t d1_width = 1;
                std::string full_target_name = engine.netlist[net_id].name;
                auto it_vdm = engine.var_dimensions.find(full_target_name);
                if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(bp.scope.empty() ? nassign->target : (bp.scope + "." + nassign->target));
                if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(nassign->target);
                int64_t base_low = 0;
                if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    base_low = it_vdm->second.dimensions[0].low();
                    if (it_vdm->second.dimensions.size() > 1) {
                        uint32_t stride0 = 1;
                        for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                            stride0 *= (uint32_t)it_vdm->second.dimensions[k].size();
                        }
                        d1_width = stride0;
                    } else {
                        const PackedStructType* st = nullptr;
                        std::string tname = engine.netlist[net_id].type_name;
                        if (tname.empty()) {
                            if (engine.var_to_struct_type.count(full_target_name)) {
                                tname = engine.var_to_struct_type.at(full_target_name);
                            } else if (engine.var_to_struct_type.count(nassign->target)) {
                                tname = engine.var_to_struct_type.at(nassign->target);
                            }
                        }
                        if (!tname.empty()) {
                            std::string scoped_t = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                            if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                            else if (!engine.simple_types.count(scoped_t) && !engine.enum_types.count(scoped_t) && engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                        }
                        if (st && st->total_width > 0) {
                            d1_width = st->total_width;
                        }
                        if (d1_width == 1) {
                            uint32_t total_w = engine.netlist[net_id].width;
                            uint32_t d0_sz = (uint32_t)it_vdm->second.dimensions[0].size();
                            if (d0_sz > 0 && total_w > d0_sz && (total_w % d0_sz == 0)) {
                                d1_width = total_w / d0_sz;
                            }
                        }
                    }
                }
                LogicVal idx_v = eval_expr(nassign->bit_idx.get(), bp.scope);
                if (!idx_v.is_unknown()) {
                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                    int64_t signed_idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty() &&
                        it_vdm->second.dimensions[0].left < it_vdm->second.dimensions[0].right) {
                        signed_idx = it_vdm->second.dimensions[0].right - signed_idx;
                    } else if (base_low != 0 && signed_idx >= base_low) {
                        signed_idx -= base_low;
                    }
                    uint32_t elem_idx = (uint32_t)signed_idx;
                    if (nassign->bit_idx2) {
                        LogicVal idx_v2 = eval_expr(nassign->bit_idx2.get(), bp.scope);
                        if (!idx_v2.is_unknown()) {
                            uint32_t d2_width = 1;
                            int64_t base_low2 = 0;
                            if (it_vdm != engine.var_dimensions.end() && it_vdm->second.dimensions.size() > 1) {
                                base_low2 = it_vdm->second.dimensions[1].low();
                                if (it_vdm->second.dimensions.size() > 2) {
                                    uint32_t stride1 = 1;
                                    for (size_t k = 2; k < it_vdm->second.dimensions.size(); ++k) {
                                        stride1 *= (uint32_t)it_vdm->second.dimensions[k].size();
                                    }
                                    d2_width = stride1;
                                }
                            }
                            if (nassign->bit_lsb2) {
                                LogicVal lsb_v2 = eval_expr(nassign->bit_lsb2.get(), bp.scope);
                                if (!lsb_v2.is_unknown()) {
                                    if (nassign->is_plus_colon2) {
                                        uint32_t b_base = idx_v2.aval;
                                        slice_w = lsb_v2.aval;
                                        lsb = elem_idx * d1_width + b_base;
                                    } else if (nassign->is_minus_colon2) {
                                        slice_w = lsb_v2.aval;
                                        uint32_t b_base = idx_v2.aval;
                                        uint32_t b_lsb = (b_base >= slice_w - 1) ? (b_base - (slice_w - 1)) : 0;
                                        lsb = elem_idx * d1_width + b_lsb;
                                    } else {
                                        uint32_t b_msb = idx_v2.aval;
                                        uint32_t b_lsb = lsb_v2.aval;
                                        if (b_msb < b_lsb) std::swap(b_msb, b_lsb);
                                        slice_w = b_msb - b_lsb + 1;
                                        lsb = elem_idx * d1_width + b_lsb;
                                    }
                                }
                            } else {
                                int64_t signed_idx2 = idx_v2.is_signed ? idx_v2.to_signed() : (int64_t)idx_v2.aval;
                                if (base_low2 != 0 && signed_idx2 >= base_low2) signed_idx2 -= base_low2;
                                uint32_t elem_idx2 = (uint32_t)signed_idx2;
                                slice_w = d2_width;
                                lsb = elem_idx * d1_width + elem_idx2 * d2_width;
                            }
                        }
                    } else if (nassign->bit_lsb) {
                        LogicVal lsb_v = eval_expr(nassign->bit_lsb.get(), bp.scope);
                        if (!lsb_v.is_unknown()) {
                            if (nassign->is_plus_colon) {
                                lsb = idx_v.aval;
                                slice_w = lsb_v.aval;
                                msb = lsb + slice_w - 1;
                            } else if (nassign->is_minus_colon) {
                                slice_w = lsb_v.aval;
                                msb = idx_v.aval;
                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                            } else {
                                msb = idx_v.aval;
                                lsb = lsb_v.aval;
                                if (msb < lsb) std::swap(msb, lsb);
                                slice_w = msb - lsb + 1;
                            }
                            if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
                        }
                    } else {
                        if (d1_width > 1) {
                            lsb = elem_idx * d1_width;
                            slice_w = d1_width;
                            msb = lsb + slice_w - 1;
                        } else {
                            lsb = elem_idx;
                            slice_w = 1;
                            msb = lsb;
                        }
                    }
                    if (slice_w > 0) {
                        LogicVal casted_slice = LogicOps::cast_width(rhs_val, slice_w, false);
                        if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, net_id, casted_slice, lsb, slice_w, true);
                        } else {
                            engine.scheduler.queue_nba(net_id, casted_slice, lsb, slice_w, true);
                        }
                        return true;
                    }
                }
            }

            LogicVal casted = (engine.netlist[net_id].type_name == "string" || rhs_val.is_string ||
                               engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                ? rhs_val
                : LogicOps::cast_width(rhs_val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed && rhs_val.is_signed);
            if (nassign->has_intra_event) {
                size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);

                if (trig_net_id != (size_t)-1) {
                    engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, net_id, casted);
                }
            } else if (nassign->intra_delay > 0) {
                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                engine.scheduler.queue_delayed_nba(wake_time, net_id, casted);
            } else {
                engine.scheduler.queue_nba(net_id, casted);
            }
        }
        return true;
    }

    return false;
}
