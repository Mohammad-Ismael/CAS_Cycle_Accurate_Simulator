#include "evaluator_internal.hpp"

Evaluator::Evaluator(Engine& eng) 
    : engine(eng), expr_eval(eng), current_bp(nullptr) {}

void Evaluator::set_current_process(BoundProcess* bp) {
    current_bp = bp;
    expr_eval.set_current_process(bp);
}

LogicVal Evaluator::eval_expr(ExpressionNode* expr, const std::string& scope) {
    return expr_eval.eval(expr, scope);
}

bool Evaluator::has_returned(const BoundProcess& bp) const {
    if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().current_frame()->returned) {
        return true;
    }
    if (!bp.call_stack.empty() && bp.call_stack.back().returned) {
        return true;
    }
    return false;
}

void Evaluator::execute_statement(StatementNode* stmt, BoundProcess& bp) {
    if (!stmt) return;
    set_current_process(&bp);

    if (has_returned(bp) || bp.loop_break || bp.loop_continue) {
        return;
    }

    if (exec_control_flow_stmt(stmt, bp)) return;
    if (auto vdecl = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        // Resolve width for type parameters, typedefs, enums, and structs in procedural declarations
        auto resolve_vdecl_width = [&](bool is_cl) -> uint32_t {
            if (is_cl) return 64;
            uint32_t eff_w = vdecl->width;
            if (vdecl->type_name.empty()) return eff_w;
            if (const PackedStructType* st = expr_eval.find_struct_type(vdecl->type_name, bp.scope)) {
                if (st->total_width > 0) return st->total_width;
            }
            std::string cur_s = bp.scope;
            while (true) {
                std::string cand = cur_s.empty() ? vdecl->type_name : (cur_s + "." + vdecl->type_name);
                auto it_si = engine.simple_types.find(cand);
                if (it_si != engine.simple_types.end() && it_si->second.width > 0) return it_si->second.width;
                auto it_et = engine.enum_types.find(cand);
                if (it_et != engine.enum_types.end() && it_et->second.width > 0) return it_et->second.width;
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
            }
            auto colon = vdecl->type_name.find("::");
            if (colon != std::string::npos) {
                std::string pkg = vdecl->type_name.substr(0, colon);
                std::string typ = vdecl->type_name.substr(colon + 2);
                auto pit = engine.package_defs.find(pkg);
                if (pit != engine.package_defs.end()) {
                    if (pit->second->simple_typedefs.count(typ) && pit->second->simple_typedefs.at(typ).width > 0)
                        return pit->second->simple_typedefs.at(typ).width;
                }
            } else {
                for (const auto& pkg_pair : engine.package_defs) {
                    if (pkg_pair.second->simple_typedefs.count(vdecl->type_name) && pkg_pair.second->simple_typedefs.at(vdecl->type_name).width > 0)
                        return pkg_pair.second->simple_typedefs.at(vdecl->type_name).width;
                }
            }
            if (engine.enum_types.count(vdecl->type_name) && engine.enum_types.at(vdecl->type_name).width > 0)
                return engine.enum_types.at(vdecl->type_name).width;
            return eff_w;
        };
        if (!bp.call_stack.empty()) {
            auto& cur_frame = bp.call_stack.back();
            if (!cur_frame.local_frame.has_var(vdecl->var_name)) {
                bool is_cl = vdecl->is_class_handle || engine.is_class(vdecl->type_name);
                uint32_t eff_w = resolve_vdecl_width(is_cl);
                cur_frame.local_frame.declare_var(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name, vdecl->is_queue, vdecl->is_dynamic_array, vdecl->is_associative_array, vdecl->assoc_key_type, vdecl->assoc_key_width);
                LocalVar* callee_lv = cur_frame.local_frame.get_var(vdecl->var_name);
                if (callee_lv && is_cl) {
                    callee_lv->is_class_handle = true;
                    callee_lv->class_type_name = !vdecl->class_type_name.empty() ? vdecl->class_type_name : vdecl->type_name;
                    callee_lv->width = 64;
                }
            }
        }
        if (expr_eval.get_context().has_active_frame()) {
            std::string static_key = "";
            bool already_init = false;
            if (vdecl->is_static) {
                std::string scope_id = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->scope_name : bp.scope;
                static_key = scope_id + "::" + vdecl->var_name;
                if (engine.initialized_procedural_static_vars.find(static_key) != engine.initialized_procedural_static_vars.end()) {
                    already_init = true;
                }
            }
            uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
            if (!vdecl->packed_dimensions.empty()) {
                uint32_t tot_w = 0;
                for (const auto& pd : vdecl->packed_dimensions) {
                    if (pd.left_expr && pd.right_expr) {
                        LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                        LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                        int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                        int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                        uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                        tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                    }
                }
                if (tot_w > 0) eff_w = tot_w;
            }
            expr_eval.get_context().declare_local(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name);
            LocalVar* lv = expr_eval.get_context().lookup_local(vdecl->var_name);
            if (lv) {
                if (vdecl->is_static) {
                    lv->is_static = true;
                    lv->static_key = static_key;
                    if (already_init) {
                        lv->value = engine.procedural_static_vars[static_key];
                        return;
                    }
                }
                if (vdecl->is_queue) {
                    lv->is_queue = true;
                    lv->queue_data = QueueObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
                }
                if (vdecl->is_dynamic_array) {
                    lv->is_dynamic_array = true;
                    lv->dyn_array_data = DynamicArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
                }
                if (vdecl->is_associative_array) {
                    lv->is_associative_array = true;
                    bool is_2st = (vdecl->type_name == "bit" || vdecl->type_name == "int" || vdecl->type_name == "byte" || vdecl->type_name == "shortint" || vdecl->type_name == "longint");
                    lv->assoc_array_data = AssociativeArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed, vdecl->assoc_key_type, vdecl->assoc_key_width, is_2st);
                    if (vdecl->init_expr) {
                        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get())) {
                            for (const auto& elem : ucat->elements) {
                                if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                    if (pm->member_name == "default") {
                                        lv->assoc_array_data.has_default_val = true;
                                        lv->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                    }
                                }
                            }
                        }
                    }
                }
                if (vdecl->is_unpacked_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->elem_width;
                    lv->array_size = vdecl->array_size;
                    lv->arr_start_idx = vdecl->arr_start_idx;
                    lv->arr_end_idx = vdecl->arr_end_idx;
                    lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
                }
                if (vdecl->is_class_handle) {
                    lv->is_class_handle = true;
                    lv->class_type_name = vdecl->class_type_name;
                    lv->value = LogicVal(64, 0, 0);
                    lv->width = 64;
                }
                if (!vdecl->unpacked_dimensions.empty()) {
                    for (const auto& udim : vdecl->unpacked_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                        if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                        if (udim.is_single) {
                            b2 = b1 > 0 ? (b1 - 1) : 0;
                            b1 = 0;
                        }
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = true;
                        lv->dimensions.push_back(info);
                    }
                    lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
                    if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                        lv->is_unpacked_array = true;
                        lv->elem_width = vdecl->width;
                        uint32_t tot = 1;
                        for (const auto& d : lv->dimensions) {
                            if (d.is_unpacked) tot *= (uint32_t)d.size();
                        }
                        lv->array_size = tot;
                        lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                        lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                        lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                    }
                }
                if (!vdecl->packed_dimensions.empty()) {
                    for (const auto& pdim : vdecl->packed_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                        if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = false;
                        lv->dimensions.push_back(info);
                    }
                    lv->is_vector_or_array = true;
                } else if (!vdecl->type_name.empty()) {
                    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                    if (tmeta) {
                        for (const auto& d : tmeta->dimensions) {
                            if (d.is_unpacked) {
                                lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                                lv->unpacked_dims++;
                            } else {
                                lv->dimensions.push_back(d);
                            }
                        }
                        lv->is_vector_or_array = true;
                    }
                } else if (vdecl->width > 1 && vdecl->type_name.empty()) {
                    lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                    lv->is_vector_or_array = true;
                }
                if (!lv->dimensions.empty()) lv->is_vector_or_array = true;
                if (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t") {
                    lv->is_chandle = true;
                    lv->width = 64;
                    lv->type_name = "chandle";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->is_semaphore || vdecl->type_name == "semaphore") {
                    lv->is_semaphore = true;
                    lv->type_name = "semaphore";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->is_mailbox || vdecl->type_name == "mailbox") {
                    lv->is_mailbox = true;
                    lv->type_name = "mailbox";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->type_name == "string") {
                    lv->type_name = "string";
                    lv->value.is_string = true;
                    lv->value.str_val = "";
                }
                if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                    lv->type_name = vdecl->type_name;
                    lv->value = LogicVal::make_real(0.0);
                }
                if (vdecl->init_expr) {
                    if (vdecl->is_dynamic_array) {
                        auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        for (auto& el : elems) {
                            el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                        }
                        lv->dyn_array_data.elements = std::move(elems);
                    } else if (vdecl->is_unpacked_array) {
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        std::vector<LogicVal> elems;
                        if (init_val.is_unpacked) {
                            elems = init_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                            if (elems.size() != lv->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                uint32_t ew = lv->elem_width;
                                uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (init_val.aval >> shift) & mask;
                                uint64_t b = (init_val.bval >> shift) & mask;
                                lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                            }
                        }
                        lv->value = init_val;
                    } else {
                        std::string target_cls = "";
                        if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                            target_cls = vdecl->class_type_name;
                        }
                        if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                            if (cnew->class_type_name.empty() && !target_cls.empty()) {
                                cnew->class_type_name = target_cls;
                            }
                        }
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        if (init_val.is_streaming && init_val.width > lv->width) {
                            throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                        }
                        init_val = pack_tagged_union_if_needed(init_val, vdecl->type_name, vdecl->var_name, lv->width, bp.scope);
                        if (vdecl->type_name == "string") {
                            lv->value = init_val;
                        } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                            lv->value = LogicVal::make_real(init_val.to_real());
                        } else {
                            lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed && init_val.is_signed);
                        }
                    }
                }
                if (vdecl->is_static && !static_key.empty()) {
                    engine.procedural_static_vars[static_key] = lv->value;
                    engine.initialized_procedural_static_vars.insert(static_key);
                }
            }
            return;
        }
        if (!bp.call_stack.empty()) {
            std::string static_key = "";
            bool already_init = false;
            if (vdecl->is_static) {
                static_key = bp.scope + "::" + vdecl->var_name;
                if (engine.initialized_procedural_static_vars.find(static_key) != engine.initialized_procedural_static_vars.end()) {
                    already_init = true;
                }
            }
            uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
            if (!vdecl->packed_dimensions.empty()) {
                uint32_t tot_w = 0;
                for (const auto& pd : vdecl->packed_dimensions) {
                    if (pd.left_expr && pd.right_expr) {
                        LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                        LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                        int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                        int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                        uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                        tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                    }
                }
                if (tot_w > 0) eff_w = tot_w;
            }
            bp.call_stack.back().local_frame.declare_var(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name, vdecl->is_queue, vdecl->is_dynamic_array, vdecl->is_associative_array, vdecl->assoc_key_type, vdecl->assoc_key_width);
            LocalVar* lv = bp.call_stack.back().local_frame.get_var(vdecl->var_name);
            if (lv && vdecl->is_static) {
                lv->is_static = true;
                lv->static_key = static_key;
                if (already_init) {
                    lv->value = engine.procedural_static_vars[static_key];
                    return;
                }
            }
            if (lv && vdecl->is_class_handle) {
                lv->is_class_handle = true;
                lv->class_type_name = vdecl->class_type_name;
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && !vdecl->unpacked_dimensions.empty()) {
                for (const auto& udim : vdecl->unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                    if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    lv->dimensions.push_back(info);
                }
                lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
            }
            if (lv && !vdecl->packed_dimensions.empty()) {
                for (const auto& pdim : vdecl->packed_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                    if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                    lv->dimensions.push_back({b1, b2, false, false, false});
                }
                lv->is_vector_or_array = true;
            } else if (lv && !vdecl->type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                if (tmeta) {
                    for (const auto& d : tmeta->dimensions) {
                        if (d.is_unpacked) {
                            lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                            lv->unpacked_dims++;
                        } else {
                            lv->dimensions.push_back(d);
                        }
                    }
                    lv->is_vector_or_array = true;
                }
            } else if (lv && vdecl->width > 1 && vdecl->type_name.empty()) {
                lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                lv->is_vector_or_array = true;
            }
            if (lv && !lv->dimensions.empty()) lv->is_vector_or_array = true;
            if (lv && (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t")) {
                lv->is_chandle = true;
                lv->width = 64;
                lv->type_name = "chandle";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && (vdecl->is_semaphore || vdecl->type_name == "semaphore")) {
                lv->is_semaphore = true;
                lv->type_name = "semaphore";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && (vdecl->is_mailbox || vdecl->type_name == "mailbox")) {
                lv->is_mailbox = true;
                lv->type_name = "mailbox";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && vdecl->type_name == "string") {
                lv->type_name = "string";
                lv->value.is_string = true;
                lv->value.str_val = "";
            }
            if (lv && vdecl->is_unpacked_array) {
                lv->is_unpacked_array = true;
                lv->elem_width = vdecl->elem_width;
                lv->array_size = vdecl->array_size;
                lv->arr_start_idx = vdecl->arr_start_idx;
                lv->arr_end_idx = vdecl->arr_end_idx;
                lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
            }
            if (vdecl->init_expr) {
                if (lv) {
                    if (vdecl->is_dynamic_array) {
                        auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        for (auto& el : elems) {
                            el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                        }
                        lv->dyn_array_data.elements = std::move(elems);
                    } else if (vdecl->is_unpacked_array) {
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        std::vector<LogicVal> elems;
                        if (init_val.is_unpacked) {
                            elems = init_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                            if (elems.size() != lv->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                uint32_t ew = lv->elem_width;
                                uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (init_val.aval >> shift) & mask;
                                uint64_t b = (init_val.bval >> shift) & mask;
                                lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                            }
                        }
                        lv->value = init_val;
                    } else {
                        std::string target_cls = "";
                        if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                            target_cls = vdecl->class_type_name;
                        }
                        if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                            if (cnew->class_type_name.empty() && !target_cls.empty()) {
                                cnew->class_type_name = target_cls;
                            }
                        }
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        if (init_val.is_streaming && init_val.width > lv->width) {
                            throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                        }
                        init_val = pack_tagged_union_if_needed(init_val, vdecl->type_name, vdecl->var_name, lv->width, bp.scope);
                        if (vdecl->type_name == "string") {
                            lv->value = init_val;
                        } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                            lv->value = LogicVal::make_real(init_val.to_real());
                        } else {
                            lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed && init_val.is_signed);
                        }
                    }
                }
                if (vdecl->is_static && !static_key.empty()) {
                    engine.procedural_static_vars[static_key] = lv->value;
                    engine.initialized_procedural_static_vars.insert(static_key);
                }
            }
            return;
        }
        if (!expr_eval.get_context().has_active_frame()) {
            expr_eval.get_context().push_frame(bp.scope);
        }
        uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
        if (!vdecl->packed_dimensions.empty()) {
            uint32_t tot_w = 0;
            for (const auto& pd : vdecl->packed_dimensions) {
                if (pd.left_expr && pd.right_expr) {
                    LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                    LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                    int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                    int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                    uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                    tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                }
            }
            if (tot_w > 0) eff_w = tot_w;
        }
        expr_eval.get_context().declare_local(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name);
        LocalVar* lv = expr_eval.get_context().lookup_local(vdecl->var_name);
        if (lv) {
            if (vdecl->is_queue) {
                lv->is_queue = true;
                lv->queue_data = QueueObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
            }
            if (vdecl->is_dynamic_array) {
                lv->is_dynamic_array = true;
                lv->dyn_array_data = DynamicArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
            }
            if (vdecl->is_associative_array) {
                lv->is_associative_array = true;
                bool is_2st = (vdecl->type_name == "bit" || vdecl->type_name == "int" || vdecl->type_name == "byte" || vdecl->type_name == "shortint" || vdecl->type_name == "longint");
                lv->assoc_array_data = AssociativeArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed, vdecl->assoc_key_type, vdecl->assoc_key_width, is_2st);
                if (vdecl->init_expr) {
                    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    lv->assoc_array_data.has_default_val = true;
                                    lv->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                    }
                }
            }
            if (vdecl->is_unpacked_array) {
                lv->is_unpacked_array = true;
                lv->elem_width = vdecl->elem_width;
                lv->array_size = vdecl->array_size;
                lv->arr_start_idx = vdecl->arr_start_idx;
                lv->arr_end_idx = vdecl->arr_end_idx;
                lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
            }
            if (vdecl->is_class_handle) {
                lv->is_class_handle = true;
                lv->class_type_name = vdecl->class_type_name;
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t") {
                lv->is_chandle = true;
                lv->width = 64;
                lv->type_name = "chandle";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_semaphore || vdecl->type_name == "semaphore") {
                lv->is_semaphore = true;
                lv->type_name = "semaphore";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_mailbox || vdecl->type_name == "mailbox") {
                lv->is_mailbox = true;
                lv->type_name = "mailbox";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->type_name == "string") {
                lv->type_name = "string";
                lv->value.is_string = true;
                lv->value.str_val = "";
            }
            if (!vdecl->unpacked_dimensions.empty()) {
                for (const auto& udim : vdecl->unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                    if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    lv->dimensions.push_back(info);
                }
                lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
            }
            if (!vdecl->packed_dimensions.empty()) {
                for (const auto& pdim : vdecl->packed_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                    if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                    lv->dimensions.push_back({b1, b2, false, false, false});
                }
                lv->is_vector_or_array = true;
            } else if (!vdecl->type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                if (tmeta) {
                    for (const auto& d : tmeta->dimensions) {
                        if (d.is_unpacked) {
                            lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                            lv->unpacked_dims++;
                        } else {
                            lv->dimensions.push_back(d);
                        }
                    }
                    lv->is_vector_or_array = true;
                }
            } else if (vdecl->width > 1 && vdecl->type_name.empty()) {
                lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                lv->is_vector_or_array = true;
            }
            if (!lv->dimensions.empty()) lv->is_vector_or_array = true;
            if (vdecl->init_expr) {
                if (vdecl->is_dynamic_array) {
                    auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                    for (auto& el : elems) {
                        el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                    }
                    lv->dyn_array_data.elements = std::move(elems);
                } else if (vdecl->is_unpacked_array) {
                    LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                    std::vector<LogicVal> elems;
                    if (init_val.is_unpacked) {
                        elems = init_val.unpacked_elements;
                    } else {
                        elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                    }
                    if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                        if (elems.size() != lv->unpacked_elements.size()) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                std::to_string(elems.size()) + ") does not match target array size (" +
                                std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                        }
                        for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                            lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                        }
                    } else {
                        for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                            uint32_t ew = lv->elem_width;
                            uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                            uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                            uint64_t a = (init_val.aval >> shift) & mask;
                            uint64_t b = (init_val.bval >> shift) & mask;
                            lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                        }
                    }
                    lv->value = init_val;
                } else {
                    std::string target_cls = "";
                    if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                        target_cls = vdecl->class_type_name;
                    }
                    if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                        if (cnew->class_type_name.empty() && !target_cls.empty()) {
                            cnew->class_type_name = target_cls;
                        }
                    }
                    LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                    if (init_val.is_streaming && init_val.width > lv->width) {
                        throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                    }
                    if (vdecl->type_name == "string") {
                        lv->value = init_val;
                    } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                        lv->value = LogicVal::make_real(init_val.to_real());
                    } else {
                        lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed);
                    }
                }
            }
        }
        return;
    }

    if (exec_oop_and_container_stmt(stmt, bp)) return;
    if (exec_system_task_stmt(stmt, bp)) return;
    if (exec_assignment_stmt(stmt, bp)) return;
}
