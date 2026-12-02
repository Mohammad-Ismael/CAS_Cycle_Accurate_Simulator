#include "evaluator_internal.hpp"

void Evaluator::exec_blocking_assign_net_target(BlockingAssignNode* assign, BoundProcess& bp,
                                                const std::string& target_name,
                                                const std::string& base_var,
                                                const std::string& member_name,
                                                const LogicVal& rhs_val) {
                std::string scoped_full = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
                QueueObject* q = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_queue) q = &local->queue_data;
                }
                if (!q && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_queue) {
                            q = &local->queue_data;
                            break;
                        }
                    }
                }
                if (!q) {
                    q = engine.get_queue(target_name, bp.scope);
                }
                if (q) {
                    if (assign->bit_idx) {
                        expr_eval.queue_dollar_stack.push_back((int64_t)q->size() - 1);
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        expr_eval.queue_dollar_stack.pop_back();
                        if (!idx_val.is_unknown()) {
                            int64_t idx = idx_val.to_signed();
                            q->set_elem(idx, rhs_val);
                        }
                        return;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        q->elements.clear();
                        for (const auto& el : elems) {
                            if (q->max_bound >= 0 && (int64_t)q->elements.size() > q->max_bound) break;
                            q->elements.push_back(q->cast_elem(el));
                        }
                        return;
                    }
                }
                DynamicArrayObject* da = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_dynamic_array) da = &local->dyn_array_data;
                }
                if (!da && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_dynamic_array) {
                            da = &local->dyn_array_data;
                            break;
                        }
                    }
                }
                if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(target_name)) {
                    da = expr_eval.get_current_this()->get_dynamic_array(target_name);
                }
                if (!da && !member_name.empty()) {
                    ClassObject* cl_p = nullptr;
                    if (base_var == "this" && expr_eval.get_current_this()) {
                        cl_p = expr_eval.get_current_this();
                    } else {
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
                        if (local && local->value.aval != 0) cl_p = engine.get_class_object(local->value.aval).get();
                        if (!cl_p) {
                            size_t nid = engine.get_net_id(bp.scope, base_var);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                                cl_p = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                    }
                    if (cl_p) {
                        if (!cl_p->has_dynamic_array(member_name) && cl_p->class_def) {
                            if (const auto* mv = cl_p->class_def->find_member_var(member_name)) {
                                if (mv->is_dynamic_array) {
                                    cl_p->dynamic_arrays[member_name] = DynamicArrayObject(member_name, mv->width, mv->is_signed);
                                }
                            }
                        }
                        da = cl_p->get_dynamic_array(member_name);
                    }
                }
                if (!da) {
                    da = engine.get_dynamic_array(target_name, bp.scope);
                }
                if (da) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            da->set_elem(idx, rhs_val);
                        }
                        return;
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
                                da->resize_and_copy((size_t)sz, *src_da);
                            } else if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                                da->allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                    da->set_elem(i, eval_expr(uc->elements[i].get(), bp.scope));
                                }
                            } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                                da->allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                    da->set_elem(i, eval_expr(cat->elements[i].get(), bp.scope));
                                }
                            } else {
                                da->allocate((size_t)sz);
                                LogicVal init_val = eval_expr(new_arr->copy_source_expr.get(), bp.scope);
                                for (size_t i = 0; i < (size_t)sz; ++i) {
                                    da->set_elem(i, init_val);
                                }
                            }
                        } else {
                            da->allocate((size_t)sz);
                        }
                        return;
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
                            da->resize_and_copy(src_da->size(), *src_da);
                            return;
                        }
                    } else if (auto src_ma = dynamic_cast<MemberAccessNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        ClassObject* src_cl = nullptr;
                        if (src_ma->var_name == "this" && expr_eval.get_current_this()) {
                            src_cl = expr_eval.get_current_this();
                        }
                        if (!src_cl && expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_ma->var_name);
                            if (loc && loc->is_class_handle && loc->value.aval != 0) src_cl = engine.get_class_object(loc->value.aval).get();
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
                            da->share_from(*src_da);
                            return;
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<MethodCallNode*>(assign->rhs.get()) || dynamic_cast<FunctionCallNode*>(assign->rhs.get()) || dynamic_cast<IndexSelectNode*>(assign->rhs.get()) || dynamic_cast<IdentifierNode*>(assign->rhs.get()) || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            uint32_t ew = da->elem_width;
                            bool is_s = da->is_signed;
                            for (auto& el : elems) {
                                if (!el.is_string) {
                                    el = LogicOps::cast_width(el, ew, is_s);
                                }
                            }
                            da->elements = std::move(elems);
                            return;
                        }
                    }
                }
                AssociativeArrayObject* assoc = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_associative_array) assoc = &local->assoc_array_data;
                }
                if (!assoc && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_associative_array) {
                            assoc = &local->assoc_array_data;
                            break;
                        }
                    }
                }
                if (!assoc) {
                    assoc = engine.get_assoc_array(target_name, bp.scope);
                }
                if (assoc) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (assoc->is_string_key) {
                                assoc->set(idx_val.to_ascii_string(), rhs_val);
                            } else {
                                uint64_t key = idx_val.aval;
                                if (assoc->key_width < 64 && assoc->key_width > 0) {
                                    key &= ((1ULL << assoc->key_width) - 1);
                                }
                                assoc->set(key, rhs_val);
                            }
                        }
                        return;
                    } else if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    assoc->has_default_val = true;
                                    assoc->default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                        return;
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
                            assoc->elements = src_assoc->elements;
                            assoc->str_elements = src_assoc->str_elements;
                            return;
                        }
                    }
                }
                std::string scoped_mem = scoped_full;
                if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
                    engine.net_map.find(scoped_full) == engine.net_map.end()) {
                    std::string cur_s = bp.scope;
                    while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + target_name) == engine.memory_map.end()) {
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (!cur_s.empty()) scoped_mem = cur_s + "." + target_name;
                    else if (engine.memory_map.find(target_name) != engine.memory_map.end()) {
                        scoped_mem = target_name;
                    }
                }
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

                    if (!mem_indices.empty()) {
                        if (!addr_unknown) {
                            int64_t addr = (int64_t)linear_addr;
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
                            if (mem_indices.size() > U) {
                                LogicVal word_val = mem.get_raw_word(linear_addr);
                                ExpressionNode* bit_sel_expr = mem_indices[U];
                                LogicVal msb_val = eval_expr(bit_sel_expr, bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    ExpressionNode* lsb_node = (U == 1) ? assign->bit_lsb2.get() : nullptr;
                                    bool plus_c = (U == 1) ? assign->is_plus_colon2 : false;
                                    bool minus_c = (U == 1) ? assign->is_minus_colon2 : false;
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
                                    if (lsb >= (uint32_t)mem.packed_lsb) {
                                        lsb -= (uint32_t)mem.packed_lsb;
                                    }
                                    word_val.deposit_slice(lsb, slice_w, rhs_val);
                                    mem.set_raw_word(linear_addr, word_val);
                                }
                            } else if (assign->bit_lsb && U <= 1) {
                                std::vector<int64_t> lhs_indices;
                                if (assign->is_plus_colon) {
                                    int64_t base = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t width = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : 1;
                                    for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base + i);
                                } else if (assign->is_minus_colon) {
                                    int64_t base = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t width = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : 1;
                                    for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base - i);
                                } else {
                                    int64_t msb = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t lsb = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : msb;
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
                                    src_elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                                }
                                for (size_t k = 0; k < lhs_indices.size() && k < src_elems.size(); ++k) {
                                    int64_t lhs_idx = lhs_indices[k];
                                    size_t target_word = mem.to_word_offset(lhs_idx);
                                    mem.set_raw_word(target_word, src_elems[k]);
                                }
                            } else if (num_u < U && mem_indices.size() == num_u) {
                                std::vector<LogicVal> src_elems;
                                if (rhs_val.is_unpacked) {
                                    src_elems = rhs_val.unpacked_elements;
                                } else {
                                    src_elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                                }
                                uint32_t subarray_len = (num_u > 0) ? u_strides[num_u - 1] : (uint32_t)mem.words.size();
                                for (size_t k = 0; k < subarray_len && k < src_elems.size(); ++k) {
                                    mem.set_raw_word(linear_addr + k, src_elems[k]);
                                }
                            } else {
                                LogicVal new_val = rhs_val;
                                if (assign->op != "=") {
                                    LogicVal cur_w = mem.get_raw_word(linear_addr);
                                    std::string bop = assign->op;
                                    if (!bop.empty() && bop.back() == '=') bop.pop_back();
                                    new_val = expr_eval.eval_binary_op(bop, cur_w, rhs_val);
                                }
                                LogicVal cur_w = mem.get_raw_word(linear_addr);
                                if (cur_w != new_val) {
                                    mem.set_raw_word(linear_addr, new_val);
                                    engine.scheduler.notify_mem_changed(scoped_mem);
                                }
                            }
                        }
                        return;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        bool mem_changed = false;
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            if (elems.size() != mem.depth) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(mem.depth) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < mem.depth; ++i) {
                                LogicVal new_w = LogicOps::cast_width(elems[i], mem.word_width, false);
                                if (mem.get_raw_word(i) != new_w) {
                                    mem.set_raw_word(i, new_w);
                                    mem_changed = true;
                                }
                            }
                        } else {
                            uint32_t ew = mem.word_width;
                            for (size_t i = 0; i < mem.depth; ++i) {
                                uint32_t shift = (uint32_t)((mem.depth - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (rhs_val.aval >> shift) & mask;
                                uint64_t b = (rhs_val.bval >> shift) & mask;
                                LogicVal new_w(ew, a, b);
                                if (mem.get_raw_word(i) != new_w) {
                                    mem.set_raw_word(i, new_w);
                                    mem_changed = true;
                                }
                            }
                        }
                        if (mem_changed) {
                            engine.scheduler.notify_mem_changed(scoped_mem);
                        }
                    }
                    return;
                }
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
                        } else if (!bp.scope.empty() && engine.net_map.find(bp.scope + "::" + base_var) != engine.net_map.end()) {
                            net_id = engine.net_map.at(bp.scope + "::" + base_var);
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
                if (net_id == (size_t)-1) {
                    if (!bp.scope.empty() && engine.net_map.find(bp.scope + "::" + target_name) != engine.net_map.end()) {
                        net_id = engine.net_map.at(bp.scope + "::" + target_name);
                    } else if (expr_eval.get_current_this()) {
                        ClassObject* cur_this = expr_eval.get_current_this();
                        if (cur_this->class_def && cur_this->class_def->has_static_member(target_name)) {
                            engine.set_class_static_var(cur_this->class_type_name, target_name, rhs_val);
                            return;
                        }
                        if (cur_this->has_property(target_name)) {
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
                            cur_this->set_property(prop_key, rhs_val);
                            return;
                        }
                    }
                }

                if (net_id != (size_t)-1) {
                    if (engine.netlist[net_id].has_procedural_assign) return;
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
                            } else if (!bp.scope.empty() && engine.var_to_struct_type.find(bp.scope + "::" + base_var) != engine.var_to_struct_type.end()) {
                                type_name = engine.var_to_struct_type.at(bp.scope + "::" + base_var);
                            } else {
                                for (const auto& pkg : bp.active_wildcard_imports) {
                                    std::string qname = pkg + "::" + base_var;
                                    if (engine.var_to_struct_type.count(qname)) {
                                        type_name = engine.var_to_struct_type.at(qname);
                                        break;
                                    }
                                }
                            }
                        }
                        const PackedStructType* cur_st = expr_eval.find_struct_type_by_member(type_name, member_name, engine.netlist[net_id].width, bp.scope);
                        if (!cur_st && !type_name.empty()) {
                            std::string scoped_type = bp.scope.empty() ? type_name : (bp.scope + "." + type_name);
                            if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) cur_st = &engine.struct_types.at(scoped_type);
                            else if (engine.struct_types.find(type_name) != engine.struct_types.end()) cur_st = &engine.struct_types.at(type_name);
                            else if (!bp.scope.empty() && engine.struct_types.find(bp.scope + "::" + type_name) != engine.struct_types.end()) cur_st = &engine.struct_types.at(bp.scope + "::" + type_name);
                            else {
                                for (const auto& pkg : bp.active_wildcard_imports) {
                                    if (engine.struct_types.count(pkg + "::" + type_name)) {
                                        cur_st = &engine.struct_types.at(pkg + "::" + type_name);
                                        break;
                                    }
                                }
                            }
                        }
                        if (cur_st) {
                            std::string remaining = member_name;
                            uint32_t accum_off = 0;
                            uint32_t cur_len = engine.netlist[net_id].width;
                            bool resolved = false;
                            const StructMember* last_sm = nullptr;
                            while (!remaining.empty() && cur_st) {
                                std::string part = remaining;
                                std::string next_part = "";
                                auto d_pos = remaining.find('.');
                                if (d_pos != std::string::npos) {
                                    part = remaining.substr(0, d_pos);
                                    next_part = remaining.substr(d_pos + 1);
                                }
                                const StructMember* sm = cur_st->get_member(part);
                                if (!sm) break;
                                last_sm = sm;
                                accum_off += sm->offset;
                                cur_len = sm->width;
                                if (next_part.empty()) {
                                    resolved = true;
                                    break;
                                }
                                cur_st = nullptr;
                                std::string next_tn = sm->type_name;
                                std::string scoped_ntn = bp.scope.empty() ? next_tn : (bp.scope + "." + next_tn);
                                if (engine.struct_types.find(scoped_ntn) != engine.struct_types.end()) cur_st = &engine.struct_types.at(scoped_ntn);
                                else if (engine.struct_types.find(next_tn) != engine.struct_types.end()) cur_st = &engine.struct_types.at(next_tn);
                                remaining = next_part;
                            }
                            if (resolved) {
                                uint32_t final_off = accum_off;
                                uint32_t final_w = cur_len;
                                if (assign->bit_idx) {
                                    uint32_t ew = (last_sm && last_sm->elem_width > 0) ? last_sm->elem_width : 1;
                                    int64_t olow = last_sm ? last_sm->outer_low : 0;
                                    if (assign->bit_lsb) {
                                        uint64_t msb = eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                        uint64_t lsb = eval_expr(assign->bit_lsb.get(), bp.scope).aval;
                                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                        uint32_t count = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                        if (eff_lsb >= (uint32_t)olow) eff_lsb -= (uint32_t)olow;
                                        final_off += eff_lsb * ew;
                                        final_w = count * ew;
                                    } else {
                                        uint64_t b_idx = eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                        if (b_idx >= (uint64_t)olow) b_idx -= (uint64_t)olow;
                                        final_off += (uint32_t)b_idx * ew;
                                        final_w = ew;
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto cur = old_v;
                                cur.deposit_slice(final_off, final_w, rhs_val);
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id, &old_v);
                                }
                                return;
                            }
                        }
                        return;
                    }
                    if (assign->bit_idx) {
                        uint32_t d1_width = 1;
                        std::string full_target_name = engine.netlist[net_id].name;
                        auto it_vdm = engine.var_dimensions.find(full_target_name);
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(bp.scope.empty() ? target_name : (bp.scope + "." + target_name));
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(target_name);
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
                                    } else if (!bp.scope.empty() && engine.var_to_struct_type.count(bp.scope + "." + target_name)) {
                                        tname = engine.var_to_struct_type.at(bp.scope + "." + target_name);
                                    }
                                }
                                if (!tname.empty()) {
                                    std::string scoped_t = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                                    if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                                    else if (!engine.simple_types.count(scoped_t) && !engine.enum_types.count(scoped_t) && engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                                }
                                if (st && st->total_width > 0) {
                                    d1_width = st->total_width;
                                } else {
                                    uint32_t total_w = engine.netlist[net_id].width;
                                    uint32_t d0_sz = (uint32_t)it_vdm->second.dimensions[0].size();
                                    if (d0_sz > 0 && total_w > d0_sz && (total_w % d0_sz == 0)) {
                                        d1_width = total_w / d0_sz;
                                    }
                                }
                            }
                        }
                        if (it_vdm != engine.var_dimensions.end() && it_vdm->second.dimensions.size() > 1 && (assign->bit_idx2 || !assign->extra_indices.empty())) {
                            std::vector<ExpressionNode*> all_indices;
                            if (assign->bit_idx) all_indices.push_back(assign->bit_idx.get());
                            if (assign->bit_idx2) all_indices.push_back(assign->bit_idx2.get());
                            for (const auto& ei : assign->extra_indices) {
                                if (ei) all_indices.push_back(ei.get());
                            }
                            size_t M = it_vdm->second.dimensions.size();
                            size_t N = all_indices.size();
                            std::vector<uint32_t> strides(M, 1);
                            for (int k = (int)M - 2; k >= 0; --k) {
                                strides[k] = strides[k + 1] * (uint32_t)it_vdm->second.dimensions[k + 1].size();
                            }
                            uint32_t total_off = 0;
                            bool any_x = false;
                            for (size_t d = 0; d < N && d < M; ++d) {
                                LogicVal iv = eval_expr(all_indices[d], bp.scope);
                                if (iv.is_unknown()) { any_x = true; break; }
                                int64_t val = iv.is_signed ? iv.to_signed() : (int64_t)iv.aval;
                                const auto& dim = it_vdm->second.dimensions[d];
                                int64_t off_in_dim = 0;
                                if (d == 1 && assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2) {
                                            off_in_dim = (dim.left >= dim.right) ? (val - dim.right) : (dim.right - val);
                                        } else if (assign->is_minus_colon2) {
                                            uint32_t w = lsb_v2.aval;
                                            int64_t b_lsb = (val >= (int64_t)w - 1) ? (val - ((int64_t)w - 1)) : 0;
                                            off_in_dim = (dim.left >= dim.right) ? (b_lsb - dim.right) : (dim.right - val);
                                        } else {
                                            int64_t lsb_val = lsb_v2.is_signed ? lsb_v2.to_signed() : (int64_t)lsb_v2.aval;
                                            if (dim.left >= dim.right) {
                                                off_in_dim = std::min(val, lsb_val) - dim.right;
                                            } else {
                                                off_in_dim = dim.right - std::max(val, lsb_val);
                                            }
                                        }
                                    }
                                } else {
                                    off_in_dim = (dim.left >= dim.right) ? (val - dim.right) : (dim.right - val);
                                }
                                if (off_in_dim < 0) off_in_dim = 0;
                                total_off += (uint32_t)off_in_dim * strides[d];
                            }
                            if (!any_x) {
                                uint32_t slice_w = (N < M) ? strides[N - 1] : 1;
                                if (assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2 || assign->is_minus_colon2) slice_w = lsb_v2.aval;
                                        else {
                                            uint32_t b_msb = eval_expr(assign->bit_idx2.get(), bp.scope).aval;
                                            uint32_t b_lsb = lsb_v2.aval;
                                            slice_w = (b_msb >= b_lsb) ? (b_msb - b_lsb + 1) : (b_lsb - b_msb + 1);
                                        }
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto cur = old_v;
                                cur.deposit_slice(total_off, slice_w, rhs_val);
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id);
                                }
                                return;
                            }
                        }
                        if (assign->bit_idx2) {
                            LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                            LogicVal idx_v2 = eval_expr(assign->bit_idx2.get(), bp.scope);
                            if (!idx_v.is_unknown() && !idx_v2.is_unknown()) {
                                uint32_t elem_idx = idx_v.aval;
                                if (base_low > 0 && elem_idx >= (uint32_t)base_low) elem_idx -= (uint32_t)base_low;
                                uint32_t lsb = 0, slice_w = 1;
                                if (assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2) {
                                            uint32_t b_base = idx_v2.aval;
                                            slice_w = lsb_v2.aval;
                                            lsb = elem_idx * d1_width + b_base;
                                        } else if (assign->is_minus_colon2) {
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
                                    slice_w = 1;
                                    lsb = elem_idx * d1_width + idx_v2.aval;
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id, &old_v);
                                }
                                return;
                            }
                        } else if (assign->bit_lsb) {
                            LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                            LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                            if (!msb_val.is_unknown() && !lsb_val.is_unknown()) {
                                uint32_t msb = 0, lsb = 0, slice_w = 0;
                                if (assign->is_plus_colon) {
                                    lsb = msb_val.aval;
                                    slice_w = lsb_val.aval;
                                    msb = lsb + slice_w - 1;
                                } else if (assign->is_minus_colon) {
                                    slice_w = lsb_val.aval;
                                    msb = msb_val.aval;
                                    lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                } else {
                                    msb = msb_val.aval;
                                    lsb = lsb_val.aval;
                                    if (msb < lsb) std::swap(msb, lsb);
                                    if (d1_width > 1 && it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                                        const auto& dim0 = it_vdm->second.dimensions[0];
                                        int64_t off_l = (dim0.left >= dim0.right) ? ((int64_t)lsb - dim0.right) : (dim0.right - (int64_t)lsb);
                                        int64_t off_m = (dim0.left >= dim0.right) ? ((int64_t)msb - dim0.right) : (dim0.right - (int64_t)msb);
                                        if (off_l > off_m) std::swap(off_l, off_m);
                                        lsb = (uint32_t)off_l * d1_width;
                                        slice_w = (uint32_t)(off_m - off_l + 1) * d1_width;
                                    } else {
                                        slice_w = msb - lsb + 1;
                                        if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id, &old_v);
                                }
                                return;
                            }
                        } else {
                            LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                            if (!idx_val.is_unknown()) {
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                if (old_v.is_string || engine.netlist[target_id].type_name == "string") {
                                    int64_t s_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                    if (s_idx >= 0 && (size_t)s_idx < old_v.str_val.size()) {
                                    char ch = (char)(rhs_val.aval & 0xFF);
                                    if (ch != 0) {
                                        auto cur = old_v;
                                        cur.str_val[s_idx] = ch;
                                        engine.netlist[target_id].set(cur);
                                        if (target_id < engine.alias_members.size()) {
                                            for (size_t other_id : engine.alias_members[target_id]) {
                                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                                    engine.netlist[other_id].set(cur);
                                                }
                                            }
                                        }
                                        engine.scheduler.notify_net_changed(target_id);
                                    }
                                    }
                                    return;
                                }
                                int64_t signed_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                if (base_low != 0 && signed_idx >= base_low) signed_idx -= base_low;
                                uint32_t elem_idx = (uint32_t)signed_idx;
                                uint32_t lsb = 0, slice_w = 1;
                                if (d1_width > 1) {
                                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                                        const auto& dim0 = it_vdm->second.dimensions[0];
                                        int64_t off = (dim0.left >= dim0.right) ? (signed_idx - dim0.right) : (dim0.right - signed_idx);
                                        if (off < 0) off = 0;
                                        lsb = (uint32_t)off * d1_width;
                                    } else {
                                        lsb = elem_idx * d1_width;
                                    }
                                    slice_w = d1_width;
                                } else {
                                    lsb = elem_idx;
                                    slice_w = 1;
                                }
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id, &old_v);
                                }
                                return;
                            }
                        }
                    } else {
                        if (engine.netlist[net_id].is_class_handle && rhs_val.aval != 0) {
                            auto rhs_obj = engine.get_class_object(rhs_val.aval);
                            std::string net_type = engine.get_class_type(target_name, bp.scope);
                            if (rhs_obj && !net_type.empty() && !rhs_obj->is_instance_of(net_type)) {
                                throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + net_type + "' per IEEE 1800-2023 section 8.26");
                            }
                        }
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        if (!engine.netlist[target_id].has_procedural_assign) {
                            LogicVal old_v = engine.netlist[target_id].value;
                            LogicVal ext_rhs = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, engine.netlist[target_id].width);
                            LogicVal casted = (engine.netlist[target_id].type_name == "string" ||
                                               engine.netlist[target_id].type_name == "real" ||
                                               engine.netlist[target_id].type_name == "shortreal")
                                ? ext_rhs
                                : LogicOps::cast_width(ext_rhs, engine.netlist[target_id].width, engine.netlist[target_id].is_signed && ext_rhs.is_signed);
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
                    }
                }
}
