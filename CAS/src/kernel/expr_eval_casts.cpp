#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::eval_cast_or_op(ExpressionNode* expr, const std::string& scope, bool& handled) {
    handled = true;
    if (auto tue = dynamic_cast<TaggedUnionExprNode*>(expr)) {
        LogicVal payload(1, 0, 0);
        if (tue->payload_expr) {
            payload = eval(tue->payload_expr.get(), scope);
        } else {
            payload = LogicVal(0, 0, 0);
        }
        LogicVal res = payload;
        res.is_tagged_union = true;
        res.tag_member = tue->member_name;
        return res;
    }

    if (auto incdec = dynamic_cast<IncDecExprNode*>(expr)) {
        LogicVal cur_val = eval(incdec->operand.get(), scope);
        LogicVal one = cur_val.is_real ? LogicVal::make_real(1.0) : LogicVal::make_known(cur_val.width, 1, cur_val.is_signed);
        LogicVal new_val = (incdec->op == "++")
            ? eval_binary_op("+", cur_val, one)
            : eval_binary_op("-", cur_val, one);
        writeback_lvalue(incdec->operand.get(), new_val, scope);
        return incdec->is_prefix ? new_val : cur_val;
    }

    if (auto assign_node = dynamic_cast<AssignExprNode*>(expr)) {
        LogicVal rhs_val = eval(assign_node->rhs.get(), scope);
        LogicVal val_to_store = rhs_val;
        if (assign_node->op != "=") {
            LogicVal lhs_val = eval(assign_node->lhs.get(), scope);
            std::string base_op = assign_node->op;
            if (!base_op.empty() && base_op.back() == '=') {
                base_op.pop_back();
            }
            val_to_store = eval_binary_op(base_op, lhs_val, rhs_val);
        }
        return writeback_lvalue(assign_node->lhs.get(), val_to_store, scope);
    }

    if (dynamic_cast<NullNode*>(expr)) {
        return LogicVal(64, 0, 0);
    }

    if (dynamic_cast<ThisNode*>(expr)) {
        if (current_this) return LogicVal(64, current_this->handle_id, 0);
        return LogicVal(64, 0, 0);
    }

    if (auto sbin = dynamic_cast<SequenceBinaryOpNode*>(expr)) {
        LogicVal l = eval(sbin->lhs.get(), scope);
        LogicVal r = eval(sbin->rhs.get(), scope);
        bool l_true = (!l.is_unknown() && l.is_true());
        bool r_true = (!r.is_unknown() && r.is_true());
        switch (sbin->op) {
            case SequenceBinaryOp::AND:
            case SequenceBinaryOp::INTERSECT:
            case SequenceBinaryOp::THROUGHOUT:
            case SequenceBinaryOp::WITHIN:
                return LogicVal(1, (l_true && r_true) ? 1 : 0, 0);
            case SequenceBinaryOp::OR:
                return LogicVal(1, (l_true || r_true) ? 1 : 0, 0);
        }
    }

    if (auto sconcat = dynamic_cast<SequenceConcatNode*>(expr)) {
        bool all_true = true;
        for (const auto& elem : sconcat->elements) {
            if (elem.expr) {
                LogicVal v = eval(elem.expr.get(), scope);
                if (v.is_unknown() || !v.is_true()) {
                    all_true = false;
                    break;
                }
            }
        }
        return LogicVal(1, all_true ? 1 : 0, 0);
    }

    if (auto rep = dynamic_cast<SequenceRepetitionNode*>(expr)) {
        return eval(rep->expr.get(), scope);
    }

    if (auto scat = dynamic_cast<SequenceConcatNode*>(expr)) {
        for (const auto& item : scat->elements) {
            if (item.expr) {
                LogicVal v = eval(item.expr.get(), scope);
                if (v.is_unknown() || !v.is_true()) return LogicVal::make_known(1, 0);
            }
        }
        return LogicVal::make_known(1, 1);
    }

    if (auto match_node = dynamic_cast<SequenceMatchItemNode*>(expr)) {
        if (!current_sva_local_vars) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sequence match item used outside sequence/property context per IEEE 1800-2023 section 16.10 & 16.11");
        }
        LogicVal val = eval(match_node->expr.get(), scope);
        if (!val.is_unknown() && val.is_true()) {
            for (const auto& a : match_node->match_assignments) {
                if (!a.is_subroutine) {
                    LogicVal rval = eval(a.expr.get(), scope);
                    auto it = current_sva_local_vars->find(a.var_name);
                    if (it != current_sva_local_vars->end() && it->second.width > 0) {
                        uint32_t target_w = it->second.width;
                        if (rval.width != target_w) {
                            rval = LogicVal(target_w, rval.aval, rval.bval);
                        }
                    }
                    (*current_sva_local_vars)[a.var_name] = rval;
                } else {
                    if (pending_subroutines) {
                        std::vector<LogicVal> evaluated_args;
                        if (auto fn = dynamic_cast<FunctionCallNode*>(a.expr.get())) {
                            for (const auto& arg : fn->args) {
                                evaluated_args.push_back(eval(arg.get(), scope));
                            }
                        }
                        pending_subroutines->push_back({a.var_name, evaluated_args, scope});
                    }
                }
            }
        }
        return val;
    }

    if (auto cnew = dynamic_cast<ClassNewNode*>(expr)) {
        if (cnew->class_type_name == "semaphore") {
            int keys = 0;
            if (!cnew->args.empty()) {
                LogicVal kval = eval(cnew->args[0].get(), scope);
                keys = kval.is_unknown() ? 0 : (int)kval.aval;
            }
            auto sobj = engine.allocate_semaphore(keys);
            return LogicVal(64, sobj->handle_id, 0);
        }
        if (cnew->class_type_name == "mailbox") {
            int bound = 0;
            if (!cnew->args.empty()) {
                LogicVal bval = eval(cnew->args[0].get(), scope);
                bound = bval.is_unknown() ? 0 : (int)bval.aval;
            }
            auto mobj = engine.allocate_mailbox(bound);
            return LogicVal(64, mobj->handle_id, 0);
        }
        if (!cnew->class_type_name.empty()) {
            auto obj = engine.allocate_class_object(cnew->class_type_name);
            bool is_shallow_copy = false;
            if (cnew->is_shallow_copy && cnew->args.size() == 1 && cnew->arg_names.empty()) {
                LogicVal arg_v = eval(cnew->args[0].get(), scope);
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
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : cnew->args) arg_vals.push_back(eval(a.get(), scope));
                    LogicVal dummy;
                    eval_class_method(obj.get(), ctor, arg_vals, dummy);
                }
            }
            return LogicVal(64, obj->handle_id, 0);
        }
        return LogicVal(64, 0, 0);
    }

    if (auto inside_node = dynamic_cast<InsideNode*>(expr)) {
        LogicVal target_val = eval(inside_node->target.get(), scope);
        bool has_unknown = false;
        for (const auto& r : inside_node->ranges) {
            if (r.high) {
                LogicVal lo = eval(r.low.get(), scope);
                LogicVal hi = eval(r.high.get(), scope);
                if (lo.is_string || lo.is_real || hi.is_string || hi.is_real || target_val.is_string || target_val.is_real) {
                    throw std::runtime_error("[CAS-DTINPCIL] Inside operator bounded range bounds must be integral values per IEEE 1800-2023 section 11.4.13");
                }
                if (target_val.is_unknown() || lo.is_unknown() || hi.is_unknown()) {
                    has_unknown = true;
                    continue;
                }
                bool is_signed = target_val.is_signed && lo.is_signed && hi.is_signed;
                if (is_signed) {
                    int64_t t = target_val.to_signed();
                    int64_t l = lo.to_signed();
                    int64_t h = hi.to_signed();
                    if ((l <= t && t <= h) || (h <= t && t <= l)) {
                        return LogicVal::make_known(1, 1);
                    }
                } else {
                    uint64_t t = target_val.aval;
                    uint64_t l = lo.aval;
                    uint64_t h = hi.aval;
                    if ((l <= t && t <= h) || (h <= t && t <= l)) {
                        return LogicVal::make_known(1, 1);
                    }
                }
            } else {
                LogicVal v = eval(r.low.get(), scope);
                LogicVal cmp = LogicOps::wildcard_eq(target_val, v);
                if (cmp.is_unknown()) {
                    has_unknown = true;
                } else if (cmp.aval == 1) {
                    return LogicVal::make_known(1, 1);
                }
            }
        }
        if (has_unknown) {
            return LogicVal::make_x(1);
        }
        return LogicVal::make_known(1, 0);
    }

    if (auto new_arr = dynamic_cast<NewArrayNode*>(expr)) {
        return eval(new_arr->size_expr.get(), scope);
    }

    if (auto cast_node = dynamic_cast<CastNode*>(expr)) {
        LogicVal val = eval(cast_node->expr.get(), scope);
        if (cast_node->width > 0) {
            return LogicOps::cast_width(val, cast_node->width, cast_node->is_signed || val.is_signed);
        }
        if (cast_node->target_type == "bit" || cast_node->target_type == "logic") {
            return LogicOps::cast_width(val, 1, false);
        }
        if (cast_node->target_type == "int" || cast_node->target_type == "integer") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(32, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "shortint") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(16, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "byte") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(8, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "longint") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(64, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "real" || cast_node->target_type == "shortreal") {
            return LogicVal::make_real(val.to_real());
        }
        std::string scoped_type = scope.empty() ? cast_node->target_type : (scope + "." + cast_node->target_type);
        const EnumType* et = nullptr;
        if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
            et = &engine.enum_types.at(scoped_type);
        } else if (engine.enum_types.find(cast_node->target_type) != engine.enum_types.end()) {
            et = &engine.enum_types.at(cast_node->target_type);
        }
        if (et) {
            return LogicOps::cast_width(val, et->width, et->is_signed);
        }
        const PackedStructType* st = nullptr;
        if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) {
            st = &engine.struct_types.at(scoped_type);
        } else if (engine.struct_types.find(cast_node->target_type) != engine.struct_types.end()) {
            st = &engine.struct_types.at(cast_node->target_type);
        }
        if (st) {
            return LogicOps::cast_width(val, st->total_width, st->is_signed);
        }
        const SimpleTypeInfo* si = nullptr;
        if (engine.simple_types.find(scoped_type) != engine.simple_types.end()) {
            si = &engine.simple_types.at(scoped_type);
        } else if (engine.simple_types.find(cast_node->target_type) != engine.simple_types.end()) {
            si = &engine.simple_types.at(cast_node->target_type);
        }
        if (si) {
            return LogicOps::cast_width(val, si->width, si->is_signed);
        }
        return val;
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(expr)) {
        if (scast->kind == CastKind::SIZE) {
            uint32_t width = scast->target_width;
            if (scast->size_expr) {
                LogicVal sv = eval(scast->size_expr.get(), scope);
                if (sv.aval > 0) width = static_cast<uint32_t>(sv.aval);
            }
            if (!scast->target_type_name.empty()) {
                bool found = false;
                std::string cur_scope = scope;
                while (!cur_scope.empty()) {
                    std::string scoped_name = cur_scope + "." + scast->target_type_name;
                    if (engine.param_map.count(scoped_name)) {
                        width = static_cast<uint32_t>(engine.param_map.at(scoped_name));
                        found = true;
                        break;
                    }
                    auto dot = cur_scope.rfind('.');
                    if (dot == std::string::npos) break;
                    cur_scope = cur_scope.substr(0, dot);
                }
                if (!found && engine.param_map.count(scast->target_type_name)) {
                    width = static_cast<uint32_t>(engine.param_map.at(scast->target_type_name));
                    found = true;
                }
                if (!found) {
                    for (const auto& pkg : engine.package_defs) {
                        if (pkg.second->param_constants.count(scast->target_type_name)) {
                            width = static_cast<uint32_t>(pkg.second->param_constants.at(scast->target_type_name));
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) {
                    std::string memb = scast->target_type_name;
                    if (memb.rfind('.') != std::string::npos) memb = memb.substr(memb.rfind('.') + 1);
                    if (Lexer::global_defines.count("RV_" + memb)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines["RV_" + memb], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count(memb)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines[memb], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count("RV_" + scast->target_type_name)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines["RV_" + scast->target_type_name], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count(scast->target_type_name)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines[scast->target_type_name], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    }
                }
            }
            LogicVal val = eval(scast->expr.get(), scope);
            if (width == 0) {
                std::string debug = "scope=" + scope + ", target_type_name=" + scast->target_type_name + "; matching params: ";
                for (const auto& kv : engine.param_map) {
                    if (kv.first.find(scast->target_type_name) != std::string::npos) {
                        debug += kv.first + "=" + std::to_string(kv.second) + "; ";
                    }
                }
                throw std::runtime_error("[CAS-DTINPCIL] Size cast bit width must be positive integer per IEEE 1800-2023 section 6.24.1: " + debug);
            }
            return LogicOps::cast_width(val, width, val.is_signed);
        }
        if (scast->kind == CastKind::SIGNED) {
            LogicVal val = eval(scast->expr.get(), scope);
            val.is_signed = true;
            return val;
        }
        if (scast->kind == CastKind::UNSIGNED) {
            LogicVal val = eval(scast->expr.get(), scope);
            val.is_signed = false;
            return val;
        }
        if (scast->kind == CastKind::TYPE) {
            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(scast->expr.get())) {
                const PackedStructType* st_cast = find_struct_type(scast->target_type_name, scope);
                if (st_cast) {
                    return eval_struct_pattern(ucat, *st_cast, scope);
                }
                std::vector<LogicVal> arr_elems = eval_array_expr(ucat, scope);
                LogicVal res = LogicVal::make_known(32, (uint64_t)arr_elems.size());
                res.is_unpacked = true;
                res.unpacked_elements = std::move(arr_elems);
                return res;
            }
            LogicVal val = eval(scast->expr.get(), scope);
            std::string target_type = scast->target_type_name;
            if (target_type == "bit" || target_type == "logic" || target_type == "reg") {
                return LogicOps::cast_width(val, 1, false);
            }
            if (target_type == "int" || target_type == "integer") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(32, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "shortint") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(16, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "byte") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(8, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "longint") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(64, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "real" || target_type == "shortreal") {
                return LogicVal::make_real(val.to_real());
            }
            if (target_type == "signed") {
                val.is_signed = true;
                return val;
            }
            if (target_type == "unsigned") {
                val.is_signed = false;
                return val;
            }
            std::string scoped_type = scope.empty() ? target_type : (scope + "." + target_type);
            const EnumType* et = nullptr;
            if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_type);
            } else if (engine.enum_types.find(target_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(target_type);
            }
            if (!et) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->enum_typedefs.count(typ)) {
                        const auto& edef = pit->second->enum_typedefs.at(typ);
                        static thread_local EnumType tmp_et;
                        tmp_et.name = typ;
                        tmp_et.width = edef->base_width;
                        tmp_et.is_signed = edef->is_signed;
                        et = &tmp_et;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->enum_typedefs.count(target_type)) {
                            const auto& edef = pkg_pair.second->enum_typedefs.at(target_type);
                            static thread_local EnumType tmp_et;
                            tmp_et.name = target_type;
                            tmp_et.width = edef->base_width;
                            tmp_et.is_signed = edef->is_signed;
                            et = &tmp_et;
                            break;
                        }
                    }
                }
            }
            if (et) {
                return LogicOps::cast_width(val, et->width, et->is_signed);
            }

            // Look up Unpacked Array Type Info
            const UnpackedArrayTypeInfo* uarr = nullptr;
            if (engine.unpacked_array_types.find(scoped_type) != engine.unpacked_array_types.end()) {
                uarr = &engine.unpacked_array_types.at(scoped_type);
            } else if (engine.unpacked_array_types.find(target_type) != engine.unpacked_array_types.end()) {
                uarr = &engine.unpacked_array_types.at(target_type);
            }
            if (!uarr) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->unpacked_array_typedefs.count(typ)) {
                        const auto& ut = pit->second->unpacked_array_typedefs.at(typ);
                        static thread_local UnpackedArrayTypeInfo tmp_uarr;
                        tmp_uarr = {ut.name, ut.elem_type, ut.elem_width, ut.elem_signed, ut.array_size, ut.start_idx, ut.end_idx};
                        uarr = &tmp_uarr;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->unpacked_array_typedefs.count(target_type)) {
                            const auto& ut = pkg_pair.second->unpacked_array_typedefs.at(target_type);
                            static thread_local UnpackedArrayTypeInfo tmp_uarr;
                            tmp_uarr = {ut.name, ut.elem_type, ut.elem_width, ut.elem_signed, ut.array_size, ut.start_idx, ut.end_idx};
                            uarr = &tmp_uarr;
                            break;
                        }
                    }
                }
            }

            // Look up Packed Struct Type Info
            const PackedStructType* st = find_struct_type(target_type, scope);
            if (!st) {
                if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) {
                    st = &engine.struct_types.at(scoped_type);
                } else if (engine.struct_types.find(target_type) != engine.struct_types.end()) {
                    st = &engine.struct_types.at(target_type);
                }
            }
            if (!st) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->struct_typedefs.count(typ)) {
                        const auto& sdef = pit->second->struct_typedefs.at(typ);
                        static thread_local PackedStructType tmp_st;
                        tmp_st.name = typ;
                        tmp_st.total_width = sdef->total_width;
                        tmp_st.is_signed = sdef->is_signed;
                        st = &tmp_st;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->struct_typedefs.count(target_type)) {
                            const auto& sdef = pkg_pair.second->struct_typedefs.at(target_type);
                            static thread_local PackedStructType tmp_st;
                            tmp_st.name = target_type;
                            tmp_st.total_width = sdef->total_width;
                            tmp_st.is_signed = sdef->is_signed;
                            st = &tmp_st;
                            break;
                        }
                    }
                }
            }

            // Look up Simple Type Info (walk up generate/block scopes before falling back to unscoped)
            const SimpleTypeInfo* si = nullptr;
            {
                std::string cur_s = scope;
                while (true) {
                    std::string cand = cur_s.empty() ? target_type : (cur_s + "." + target_type);
                    auto it_si = engine.simple_types.find(cand);
                    if (it_si != engine.simple_types.end()) {
                        si = &it_si->second;
                        break;
                    }
                    if (cur_s.empty()) break;
                    auto dot = cur_s.rfind('.');
                    cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                }
            }
            if (!si) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->simple_typedefs.count(typ)) {
                        const auto& styp = pit->second->simple_typedefs.at(typ);
                        static thread_local SimpleTypeInfo tmp_si;
                        tmp_si = {styp.name, styp.base_type, styp.width, styp.is_signed};
                        si = &tmp_si;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->simple_typedefs.count(target_type)) {
                            const auto& styp = pkg_pair.second->simple_typedefs.at(target_type);
                            static thread_local SimpleTypeInfo tmp_si;
                            tmp_si = {styp.name, styp.base_type, styp.width, styp.is_signed};
                            si = &tmp_si;
                            break;
                        }
                    }
                }
            }
            if (!si && Parser::global_simple_typedefs.count(scoped_type)) {
                static thread_local SimpleTypeInfo tmp_si;
                tmp_si = {target_type, "logic", Parser::global_simple_typedefs.at(scoped_type), false};
                si = &tmp_si;
            } else if (!si && Parser::global_simple_typedefs.count(target_type)) {
                static thread_local SimpleTypeInfo tmp_si;
                tmp_si = {target_type, "logic", Parser::global_simple_typedefs.at(target_type), false};
                si = &tmp_si;
            }

            if (target_type == "string") {
                return LogicVal::make_string(val.to_ascii_string());
            }
            if (target_type == "time" || target_type == "realtime" || target_type == "longint") {
                return LogicOps::cast_width(val, 64, target_type == "longint");
            }
            if (target_type == "integer" || target_type == "int") {
                return LogicOps::cast_width(val, 32, true);
            }
            if (target_type == "shortint") {
                return LogicOps::cast_width(val, 16, true);
            }
            if (target_type == "byte") {
                return LogicOps::cast_width(val, 8, true);
            }
            if (target_type == "bit" || target_type == "logic" || target_type == "reg") {
                return LogicOps::cast_width(val, 1, false);
            }

            std::string scoped_cls = scope.empty() ? target_type : (scope + "." + target_type);
            if (engine.class_defs.count(target_type) || engine.class_defs.count(scoped_cls)) {
                return val;
            }

            if (!uarr && !st && !si) {
                uint32_t param_w = 0;
                if (engine.param_map.count(target_type)) param_w = static_cast<uint32_t>(engine.param_map.at(target_type));
                else if (!scope.empty() && engine.param_map.count(scope + "." + target_type)) param_w = static_cast<uint32_t>(engine.param_map.at(scope + "." + target_type));
                else {
                    for (const auto& pkg : engine.package_defs) {
                        if (pkg.second->param_constants.count(target_type)) {
                            param_w = static_cast<uint32_t>(pkg.second->param_constants.at(target_type));
                            break;
                        }
                    }
                }
                if (param_w > 0) {
                    return LogicOps::cast_width(val, param_w, val.is_signed);
                }
                throw std::runtime_error("[CAS-DTINPCIL] Undefined or unresolved type identifier in static cast per IEEE 1800-2023 section 6.24.1: '" + target_type + "'");
            }

            // Flatten source to bitstream
            std::vector<std::pair<bool, bool>> stream_bits;
            bool got_stream = get_stream_bits(scast->expr.get(), scope, stream_bits);
            if (!got_stream) {
                if (val.is_unpacked) {
                    for (const auto& elem : val.unpacked_elements) {
                        for (int b = (int)elem.width - 1; b >= 0; --b) {
                            stream_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                        }
                    }
                } else {
                    for (int b = (int)val.width - 1; b >= 0; --b) {
                        stream_bits.push_back({ (bool)((val.aval >> b) & 1), (bool)((val.bval >> b) & 1) });
                    }
                }
            }
            uint32_t src_width = (uint32_t)stream_bits.size();

            // Destination 1: Unpacked Array
            if (uarr) {
                uint32_t target_width = uarr->total_bit_width();
                if (src_width != target_width) {
                    throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination type '" + target_type + "' size (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                }
                uint64_t a_all = 0, b_all = 0;
                for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                    if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                    if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                }
                LogicVal res(target_width, a_all, b_all, uarr->elem_signed);
                res.is_unpacked = true;
                res.unpacked_elements.resize(uarr->array_size);
                for (size_t i = 0; i < uarr->array_size; ++i) {
                    uint64_t ea = 0, eb = 0;
                    for (size_t b = 0; b < uarr->elem_width; ++b) {
                        size_t bit_idx = i * uarr->elem_width + b;
                        if (bit_idx < stream_bits.size()) {
                            if (stream_bits[bit_idx].first) ea |= (1ULL << (uarr->elem_width - 1 - b));
                            if (stream_bits[bit_idx].second) eb |= (1ULL << (uarr->elem_width - 1 - b));
                        }
                    }
                    res.unpacked_elements[i] = LogicVal(uarr->elem_width, ea, eb, uarr->elem_signed);
                }
                return res;
            }

            // Destination 2: Packed Struct
            if (st) {
                if (val.is_unpacked) {
                    uint32_t target_width = st->total_width;
                    if (src_width != target_width) {
                        throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination struct '" + target_type + "' width (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                    }
                    uint64_t a_all = 0, b_all = 0;
                    for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                        if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                        if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                    }
                    return LogicVal(target_width, a_all, b_all, st->is_signed);
                } else {
                    return LogicOps::cast_width(val, st->total_width, st->is_signed);
                }
            }

            // Destination 3: Simple Type / Vector Type
            if (si) {
                if (val.is_unpacked) {
                    uint32_t target_width = si->width;
                    if (src_width != target_width) {
                        throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination type '" + target_type + "' width (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                    }
                    uint64_t a_all = 0, b_all = 0;
                    for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                        if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                        if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                    }
                    return LogicVal(target_width, a_all, b_all, si->is_signed);
                } else {
                    return LogicOps::cast_width(val, si->width, si->is_signed);
                }
            }

            return val;
        }
    }

    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        LogicVal val = eval(un->operand.get(), scope);

        if (val.is_real) {
            if (un->op == "+") return val;
            if (un->op == "-") return LogicVal::make_real(-val.real_val);
            if (un->op == "!") return LogicVal::make_known(1, (val.real_val == 0.0) ? 1 : 0);
        }

        // 2-State fast path (<= 64-bit, known)
        if (val.is_clean_2state_64()) {
            uint64_t a = val.get_raw_u64();
            uint64_t mask = (val.width >= 64) ? ~0ULL : ((1ULL << val.width) - 1);
            if (un->op == "!") {
                return LogicVal::from_u64_2state((a == 0) ? 1 : 0, 1);
            }
            if (un->op == "~") {
                return LogicVal::from_u64_2state((~a) & mask, val.width);
            }
            if (un->op == "+") {
                return val;
            }
            if (un->op == "-") {
                uint64_t neg_a = (~a + 1) & mask;
                return LogicVal::from_u64_2state(neg_a, val.width, true);
            }
            if (un->op == "&") {
                return LogicVal::from_u64_2state(((a & mask) == mask) ? 1 : 0, 1);
            }
            if (un->op == "~&") {
                return LogicVal::from_u64_2state(((a & mask) == mask) ? 0 : 1, 1);
            }
            if (un->op == "|") {
                return LogicVal::from_u64_2state((a != 0) ? 1 : 0, 1);
            }
            if (un->op == "~|") {
                return LogicVal::from_u64_2state((a == 0) ? 1 : 0, 1);
            }
            if (un->op == "^") {
                return LogicVal::from_u64_2state(__builtin_parityll(a & mask), 1);
            }
            if (un->op == "~^" || un->op == "^~") {
                return LogicVal::from_u64_2state(!__builtin_parityll(a & mask), 1);
            }
        }

        // Logical and Bitwise Unary
        if (un->op == "!") {
            if (val.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (val.aval == 0) ? 1 : 0);
        }
        if (un->op == "~") return LogicOps::bitwise_not(val);
        if (un->op == "+") return val;
        if (un->op == "-") {
            if (val.is_unknown()) return LogicVal::make_x(val.width);
            if (val.width <= 64) {
                uint64_t mask = (val.width >= 64) ? ~0ULL : ((1ULL << val.width) - 1);
                uint64_t neg_a = (~val.aval + 1) & mask;
                return LogicVal(val.width, neg_a, 0, true);
            }
            LogicVal res(val.width, 0, 0, true);
            size_t nwords = ((size_t)val.width + 63) / 64;
            res.wide_aval.assign(nwords, 0ULL);
            res.wide_bval.assign(nwords, 0ULL);
            uint64_t carry = 1;
            for (size_t i = 0; i < nwords; ++i) {
                uint64_t cur = (i < val.wide_aval.size()) ? val.wide_aval[i] : ((i == 0) ? val.aval : 0ULL);
                uint64_t inv = ~cur;
                uint64_t sum = inv + carry;
                carry = (sum < inv || (carry && inv == ~0ULL)) ? 1 : 0;
                res.wide_aval[i] = sum;
            }
            res.aval = res.wide_aval.empty() ? 0 : res.wide_aval[0];
            res.mask();
            return res;
        }

        // Unary Reductions (§11.4.3)
        if (un->op == "&")  return LogicOps::reduce_and(val);
        if (un->op == "~&") return LogicOps::reduce_nand(val);
        if (un->op == "|")  return LogicOps::reduce_or(val);
        if (un->op == "~|") return LogicOps::reduce_nor(val);
        if (un->op == "^")  return LogicOps::reduce_xor(val);
        if (un->op == "~^" || un->op == "^~") return LogicOps::reduce_xnor(val);
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(expr)) {
        LogicVal cond = eval(tern->condition.get(), scope);
        if (cond.is_clean_2state_64()) {
            return (cond.get_raw_u64() != 0) ? eval(tern->true_expr.get(), scope) : eval(tern->false_expr.get(), scope);
        }
        LogicVal t_val = eval(tern->true_expr.get(), scope);
        LogicVal f_val = eval(tern->false_expr.get(), scope);
        return LogicOps::ternary(cond, t_val, f_val);
    }

    handled = false;
    return LogicVal::make_x(1);
}
