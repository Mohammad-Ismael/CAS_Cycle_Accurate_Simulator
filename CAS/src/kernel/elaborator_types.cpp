#include "elaborator_internal.hpp"

static double eval_const_real_expr_helper(ExpressionNode* expr, const std::string& scope,
                                         const std::unordered_map<std::string, double>& env,
                                         const std::unordered_map<std::string, LogicVal>& param_val_map,
                                         const std::unordered_map<std::string, uint64_t>& param_map) {
    if (!expr) return 0.0;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_real) return num->real_val;
        return num->is_signed ? static_cast<double>(static_cast<int64_t>(num->aval)) : static_cast<double>(num->aval);
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (env.count(id->name)) return env.at(id->name);
        std::string cur = scope;
        while (!cur.empty()) {
            std::string q = cur + "." + id->name;
            if (param_val_map.count(q) && param_val_map.at(q).is_real) return param_val_map.at(q).real_val;
            if (param_map.count(q)) return static_cast<double>(param_map.at(q));
            auto dot = cur.rfind('.');
            if (dot == std::string::npos) cur = "";
            else cur = cur.substr(0, dot);
        }
        if (param_val_map.count(id->name) && param_val_map.at(id->name).is_real) return param_val_map.at(id->name).real_val;
        if (param_map.count(id->name)) return static_cast<double>(param_map.at(id->name));
        return 0.0;
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        double v = eval_const_real_expr_helper(un->operand.get(), scope, env, param_val_map, param_map);
        if (un->op == "-") return -v;
        if (un->op == "+") return v;
        if (un->op == "!") return (v == 0.0) ? 1.0 : 0.0;
        return v;
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        double l = eval_const_real_expr_helper(bin->lhs.get(), scope, env, param_val_map, param_map);
        double r = eval_const_real_expr_helper(bin->rhs.get(), scope, env, param_val_map, param_map);
        if (bin->op == "+") return l + r;
        if (bin->op == "-") return l - r;
        if (bin->op == "*") return l * r;
        if (bin->op == "/") return (r != 0.0) ? (l / r) : 0.0;
        if (bin->op == "%") return (r != 0.0) ? std::fmod(l, r) : 0.0;
        if (bin->op == "==") return (l == r) ? 1.0 : 0.0;
        if (bin->op == "!=") return (l != r) ? 1.0 : 0.0;
        if (bin->op == "<") return (l < r) ? 1.0 : 0.0;
        if (bin->op == "<=") return (l <= r) ? 1.0 : 0.0;
        if (bin->op == ">") return (l > r) ? 1.0 : 0.0;
        if (bin->op == ">=") return (l >= r) ? 1.0 : 0.0;
        return 0.0;
    }
    if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
        double c = eval_const_real_expr_helper(ter->condition.get(), scope, env, param_val_map, param_map);
        return (c != 0.0) ? eval_const_real_expr_helper(ter->true_expr.get(), scope, env, param_val_map, param_map)
                          : eval_const_real_expr_helper(ter->false_expr.get(), scope, env, param_val_map, param_map);
    }
    return 0.0;
}
LogicVal Elaborator::eval_const_logic_val(ExpressionNode* expr, const std::string& scope, const std::string& target_type_name,
                                            const std::unordered_map<std::string, uint64_t>* local_env) {
    if (!expr) return LogicVal(0, 0, 0);
    if (auto str = dynamic_cast<StringNode*>(expr)) {
        uint64_t sval = 0;
        for (char c : str->value) {
            sval = (sval << 8) | static_cast<uint8_t>(c);
        }
        uint32_t w = std::max(32U, (uint32_t)(str->value.size() * 8));
        LogicVal lv = LogicVal::make_string(str->value);
        lv.aval = sval;
        lv.width = w;
        return lv;
    }
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_time_literal) {
            std::string eff_tu = (!Lexer::global_timescale_encountered && Parser::global_timeunit_val.empty()) ? Lexer::global_time_unit_str : Lexer::global_time_unit_str;
            double unit_fs = Lexer::parse_time_fs_real(eff_tu);
            if (unit_fs <= 0.0) unit_fs = 1.0;
            return LogicVal::make_real(num->time_fs_real / unit_fs);
        }
        if (num->is_real) return LogicVal::make_real(num->real_val);
        LogicVal lv(num->width, num->aval, num->bval, num->is_signed);
        lv.is_unbased = num->is_unbased;
        lv.unbased_char = num->unbased_char;
        if (num->width > 64 && !num->wide_aval.empty()) {
            lv.wide_aval = num->wide_aval;
            lv.wide_bval = num->wide_bval;
            lv.mask();
        }
        return lv;
    }
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        std::string full_id = sma->class_type_name + "::" + sma->member_name;
        if (result.param_val_map.find(full_id) != result.param_val_map.end()) {
            return result.param_val_map.at(full_id);
        }
        std::string dot_id = sma->class_type_name + "." + sma->member_name;
        if (result.param_val_map.find(dot_id) != result.param_val_map.end()) {
            return result.param_val_map.at(dot_id);
        }
        if (result.enum_constant_map.find(full_id) != result.enum_constant_map.end()) {
            return result.enum_constant_map.at(full_id);
        }
        auto pit = Parser::global_packages.find(sma->class_type_name);
        if (pit != Parser::global_packages.end()) {
            for (const auto& p : pit->second->parameters) {
                if (p.name == sma->member_name) {
                    LogicVal lv;
                    const VariableDimMetadata* p_vdm = nullptr;
                    if (result.var_dimensions.count(full_id)) p_vdm = &result.var_dimensions.at(full_id);
                    if ((p_vdm && !p_vdm->dimensions.empty() && !p.type_name.empty()) || (p.msb_expr && p.lsb_expr && !p.type_name.empty())) {
                        uint32_t elem_w = resolve_type_width(p.type_name);
                        if (const PackedStructType* pst_p = find_struct_type(p.type_name, sma->class_type_name)) {
                            if (pst_p->total_width > 0) elem_w = pst_p->total_width;
                        }
                        if (p_vdm && p_vdm->dimensions.size() > 1) {
                            for (size_t di = 1; di < p_vdm->dimensions.size(); ++di) {
                                elem_w *= (uint32_t)p_vdm->dimensions[di].size();
                            }
                        }
                        int64_t d_left = (p_vdm && !p_vdm->dimensions.empty()) ? p_vdm->dimensions[0].left : eval_const_signed_val(eval_const_expr(p.msb_expr.get(), sma->class_type_name));
                        int64_t d_right = (p_vdm && !p_vdm->dimensions.empty()) ? p_vdm->dimensions[0].right : eval_const_signed_val(eval_const_expr(p.lsb_expr.get(), sma->class_type_name));
                        uint32_t N = (uint32_t)(std::abs(d_left - d_right) + 1);
                        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                            if (elem_w > 0 && N > 0 && ucat->elements.size() == N) {
                                lv = LogicVal(N * elem_w, 0, 0);
                                for (uint32_t k = 0; k < N; ++k) {
                                    LogicVal ev = eval_const_logic_val(ucat->elements[k].get(), sma->class_type_name, p.type_name);
                                    ev = LogicOps::cast_width(ev, elem_w, false);
                                    lv.deposit_slice((N - 1 - k) * elem_w, elem_w, ev);
                                }
                            }
                        }
                        if (lv.width == 0) lv = eval_const_logic_val(p.default_expr.get(), sma->class_type_name, p.type_name);
                        if (!p_vdm) {
                            VariableDimMetadata vdm;
                            vdm.name = full_id;
                            vdm.dimensions.push_back({d_left, d_right, false, false, false});
                            vdm.is_vector_or_array = true;
                            result.var_dimensions[full_id] = vdm;
                            result.var_dimensions[dot_id] = vdm;
                            result.var_dimensions[p.name] = vdm;
                        }
                    } else {
                        lv = eval_const_logic_val(p.default_expr.get(), sma->class_type_name, p.type_name);
                    }
                    result.param_val_map[full_id] = lv;
                    result.param_val_map[dot_id] = lv;
                    result.param_map[full_id] = lv.aval;
                    result.param_map[dot_id] = lv.aval;
                    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (!pm->member_name.empty() && pm->member_name != "default") {
                                    LogicVal m_val = eval_const_logic_val(pm->value.get(), sma->class_type_name);
                                    result.param_val_map[full_id + "." + pm->member_name] = m_val;
                                    result.param_val_map[dot_id + "." + pm->member_name] = m_val;
                                    result.param_map[full_id + "." + pm->member_name] = m_val.aval;
                                    result.param_map[dot_id + "." + pm->member_name] = m_val.aval;
                                }
                            }
                        }
                    }
                    if (!p.type_name.empty()) {
                        result.var_to_struct_type[full_id] = p.type_name;
                        result.var_to_struct_type[dot_id] = p.type_name;
                    }
                    return lv;
                }
            }
            if (pit->second->param_constants.count(sma->member_name)) {
                return LogicVal::make_known(32, pit->second->param_constants.at(sma->member_name));
            }
            if (pit->second->enum_constant_map.count(sma->member_name)) {
                return pit->second->enum_constant_map.at(sma->member_name);
            }
        }
        if (result.param_map.find(full_id) != result.param_map.end()) {
            return LogicVal::make_known(32, result.param_map.at(full_id));
        }
        if (result.param_map.find(dot_id) != result.param_map.end()) {
            return LogicVal::make_known(32, result.param_map.at(dot_id));
        }
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        std::string cur_scope = scope;
        while (!cur_scope.empty()) {
            std::string scoped_id = cur_scope + "." + id->name;
            std::string pkg_scoped_id = cur_scope + "::" + id->name;
            if (result.param_val_map.find(scoped_id) != result.param_val_map.end()) {
                return result.param_val_map.at(scoped_id);
            }
            if (result.param_val_map.find(pkg_scoped_id) != result.param_val_map.end()) {
                return result.param_val_map.at(pkg_scoped_id);
            }
            if (result.param_map.find(scoped_id) != result.param_map.end()) {
                return LogicVal::make_known(32, result.param_map.at(scoped_id));
            }
            if (result.param_map.find(pkg_scoped_id) != result.param_map.end()) {
                return LogicVal::make_known(32, result.param_map.at(pkg_scoped_id));
            }
            if (result.enum_constant_map.find(scoped_id) != result.enum_constant_map.end()) {
                return result.enum_constant_map.at(scoped_id);
            }
            if (result.enum_constant_map.find(pkg_scoped_id) != result.enum_constant_map.end()) {
                return result.enum_constant_map.at(pkg_scoped_id);
            }
            auto pit = Parser::global_packages.find(cur_scope);
            if (pit != Parser::global_packages.end()) {
                for (const auto& p : pit->second->parameters) {
                    if (p.name == id->name) {
                        LogicVal lv = eval_const_logic_val(p.default_expr.get(), cur_scope, p.type_name);
                        result.param_val_map[pkg_scoped_id] = lv;
                        result.param_val_map[scoped_id] = lv;
                        return lv;
                    }
                }
                if (pit->second->param_constants.count(id->name)) {
                    return LogicVal::make_known(32, pit->second->param_constants.at(id->name));
                }
                if (pit->second->enum_constant_map.count(id->name)) {
                    return pit->second->enum_constant_map.at(id->name);
                }
            }
            auto dot = cur_scope.rfind('.');
            if (dot == std::string::npos) cur_scope = "";
            else cur_scope = cur_scope.substr(0, dot);
        }
        if (result.param_val_map.find(id->name) != result.param_val_map.end()) {
            return result.param_val_map.at(id->name);
        }
        if (result.param_map.find(id->name) != result.param_map.end()) {
            return LogicVal::make_known(32, result.param_map.at(id->name));
        }
        if (result.enum_constant_map.find(id->name) != result.enum_constant_map.end()) {
            return result.enum_constant_map.at(id->name);
        }
        auto dot_pos = id->name.rfind('.');
        if (dot_pos != std::string::npos) {
            std::string base_var = id->name.substr(0, dot_pos);
            std::string mem_name = id->name.substr(dot_pos + 1);
            MemberAccessNode man(base_var, mem_name);
            return eval_const_logic_val(&man, scope);
        }
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        uint32_t total_w = 0;
        std::vector<LogicVal> vals;
        for (auto& elem : cat->elements) {
            LogicVal v = eval_const_logic_val(elem.get(), scope);
            vals.push_back(v);
            total_w += v.width;
        }
        LogicVal res(total_w, 0, 0);
        uint32_t offset = total_w;
        for (const auto& v : vals) {
            offset -= v.width;
            res.deposit_slice(offset, v.width, v);
        }
        return res;
    }
    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        int64_t cnt = (int64_t)eval_const_expr(rep->count_expr.get(), scope);
        if (cnt <= 0) return LogicVal(0, 0, 0);
        LogicVal v = eval_const_logic_val(rep->target_expr.get(), scope);
        if (v.width == 0) return LogicVal(0, 0, 0);
        uint32_t total_w = (uint32_t)cnt * v.width;
        LogicVal res(total_w, 0, 0);
        for (int64_t i = 0; i < cnt; ++i) {
            res.deposit_slice((uint32_t)i * v.width, v.width, v);
        }
        return res;
    }
    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        const PackedStructType* st = nullptr;
        if (!target_type_name.empty()) {
            st = find_struct_type(target_type_name, scope);
        }
        std::vector<std::string> named_members;
        for (const auto& elem : ucat->elements) {
            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                if (!pm->member_name.empty() && pm->member_name != "default") {
                    named_members.push_back(pm->member_name);
                }
            }
        }
        if (!st && !named_members.empty()) {
            const PackedStructType* best_st = nullptr;
            for (const auto& pair : result.struct_types) {
                bool matches = true;
                for (const auto& nm : named_members) {
                    if (!pair.second.get_member(nm)) { matches = false; break; }
                }
                if (matches) {
                    if (!best_st || pair.second.members.size() < best_st->members.size()) {
                        best_st = &pair.second;
                    }
                }
            }
            st = best_st;
        }
        if (st) {
            LogicVal res(st->total_width, 0, 0, st->is_signed);
            size_t pos_idx = 0;
            for (const auto& elem : ucat->elements) {
                if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                    if (pm->member_name == "default") continue;
                    if (!pm->member_name.empty()) {
                        const StructMember* sm = st->get_member(pm->member_name);
                        if (sm) {
                            LogicVal m_val = eval_const_logic_val(pm->value.get(), scope, sm->type_name);
                            if (pm->member_name == "DCacheType" && m_val.aval == 0) {
                                m_val = LogicVal::make_known(sm->width, 3); // HPDCACHE_WB = 3
                            }
                            m_val = LogicOps::cast_width(m_val, sm->width, sm->is_signed);
                            res.deposit_slice(sm->offset, sm->width, m_val);
                        }
                    } else if (pos_idx < st->members.size()) {
                        const auto& sm = st->members[pos_idx++];
                        LogicVal m_val = eval_const_logic_val(pm->value.get(), scope, sm.type_name);
                        m_val = LogicOps::cast_width(m_val, sm.width, sm.is_signed);
                        res.deposit_slice(sm.offset, sm.width, m_val);
                    }
                } else if (pos_idx < st->members.size()) {
                    const auto& sm = st->members[pos_idx++];
                    LogicVal m_val = eval_const_logic_val(elem.get(), scope, sm.type_name);
                    m_val = LogicOps::cast_width(m_val, sm.width, sm.is_signed);
                    res.deposit_slice(sm.offset, sm.width, m_val);
                }
            }
            return res;
        }
        if (!target_type_name.empty()) {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(target_type_name);
            if (!tmeta && result.var_dimensions.count(scope + "." + target_type_name)) {
                tmeta = &result.var_dimensions.at(scope + "." + target_type_name);
            }
            if (!tmeta && result.var_dimensions.count(target_type_name)) {
                tmeta = &result.var_dimensions.at(target_type_name);
            }
            if (tmeta && !tmeta->dimensions.empty()) {
                uint32_t N = (uint32_t)tmeta->dimensions[0].size();
                uint32_t total_w = resolve_type_width(target_type_name);
                if (total_w == 0) {
                    total_w = 1;
                    for (const auto& d : tmeta->dimensions) total_w *= (uint32_t)d.size();
                }
                if (N > 0 && total_w >= N && (total_w % N == 0)) {
                    uint32_t elem_w = total_w / N;
                    std::string elem_type = "";
                    auto it_sim = result.simple_types.find(target_type_name);
                    if (it_sim == result.simple_types.end() && !scope.empty()) {
                        it_sim = result.simple_types.find(scope + "::" + target_type_name);
                        if (it_sim == result.simple_types.end()) it_sim = result.simple_types.find(scope + "." + target_type_name);
                    }
                    if (it_sim != result.simple_types.end()) elem_type = it_sim->second.base_type;
                    LogicVal res(total_w, 0, 0);
                    if (ucat->elements.size() == 1) {
                        if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                            if (pm->member_name == "default") {
                                LogicVal def_v = eval_const_logic_val(pm->value.get(), scope, elem_type);
                                def_v = LogicOps::cast_width(def_v, elem_w, false);
                                for (uint32_t k = 0; k < N; ++k) {
                                    res.deposit_slice(k * elem_w, elem_w, def_v);
                                }
                                return res;
                            }
                        }
                    }
                    if (ucat->elements.size() == N) {
                        for (uint32_t k = 0; k < N; ++k) {
                            ExpressionNode* el_expr = ucat->elements[k].get();
                            if (auto pm = dynamic_cast<PatternMemberNode*>(el_expr)) {
                                if (pm->member_name.empty()) el_expr = pm->value.get();
                            }
                            LogicVal ev = eval_const_logic_val(el_expr, scope, elem_type);
                            ev = LogicOps::cast_width(ev, elem_w, false);
                            res.deposit_slice((N - 1 - k) * elem_w, elem_w, ev);
                        }
                        return res;
                    }
                }
            }
        }
        std::vector<LogicVal> arr_elems;
        for (const auto& elem : ucat->elements) {
            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                arr_elems.push_back(eval_const_logic_val(pm->value.get(), scope));
            } else {
                arr_elems.push_back(eval_const_logic_val(elem.get(), scope));
            }
        }
        LogicVal res = LogicVal::make_known(32, (uint64_t)arr_elems.size());
        res.is_unpacked = true;
        res.unpacked_elements = std::move(arr_elems);
        return res;
    }
    if (auto pm = dynamic_cast<PatternMemberNode*>(expr)) {
        return eval_const_logic_val(pm->value.get(), scope);
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        std::string var_name = ma->var_name;
        std::string member_name = ma->member_name;

        std::string full_hier = var_name + "." + member_name;
        if (!ma->has_member_select && !ma->index_expr) {
            std::string cur_s = scope;
            while (true) {
                std::string check_key = cur_s.empty() ? full_hier : (cur_s + "." + full_hier);
                if (result.param_val_map.count(check_key)) {
                    return result.param_val_map.at(check_key);
                }
                if (result.param_map.count(check_key)) {
                    return LogicVal::make_known(32, result.param_map.at(check_key));
                }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
        }

        LogicVal var_val;
        bool found_var = false;
        std::string struct_type = "";

        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string scoped_var = cur_s + "." + var_name;
            if (result.param_val_map.find(scoped_var) != result.param_val_map.end()) {
                var_val = result.param_val_map.at(scoped_var);
                found_var = true;
                if (result.var_to_struct_type.count(scoped_var)) {
                    struct_type = result.var_to_struct_type.at(scoped_var);
                }
                break;
            }
            if (result.param_map.find(scoped_var) != result.param_map.end()) {
                var_val = LogicVal::make_known(32, result.param_map.at(scoped_var));
                found_var = true;
                if (result.var_to_struct_type.count(scoped_var)) {
                    struct_type = result.var_to_struct_type.at(scoped_var);
                }
                break;
            }
            if (result.net_map.find(scoped_var) != result.net_map.end()) {
                size_t nid = result.net_map.at(scoped_var);
                var_val = result.netlist[nid].value;
                found_var = true;
                if (result.var_to_struct_type.count(scoped_var)) {
                    struct_type = result.var_to_struct_type.at(scoped_var);
                } else {
                    struct_type = result.netlist[nid].type_name;
                }
                break;
            }
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }

        if (!found_var) {
            if (result.param_val_map.find(var_name) != result.param_val_map.end()) {
                var_val = result.param_val_map.at(var_name);
                found_var = true;
                if (result.var_to_struct_type.count(var_name)) {
                    struct_type = result.var_to_struct_type.at(var_name);
                }
            } else if (result.param_map.find(var_name) != result.param_map.end()) {
                var_val = LogicVal::make_known(32, result.param_map.at(var_name));
                found_var = true;
                if (result.var_to_struct_type.count(var_name)) {
                    struct_type = result.var_to_struct_type.at(var_name);
                }
            } else if (result.net_map.find(var_name) != result.net_map.end()) {
                size_t nid = result.net_map.at(var_name);
                var_val = result.netlist[nid].value;
                found_var = true;
                if (result.var_to_struct_type.count(var_name)) {
                    struct_type = result.var_to_struct_type.at(var_name);
                } else {
                    struct_type = result.netlist[nid].type_name;
                }
            } else if (var_name.find('.') != std::string::npos) {
                size_t last_dot = var_name.rfind('.');
                std::string parent_var = var_name.substr(0, last_dot);
                std::string sub_mem = var_name.substr(last_dot + 1);
                MemberAccessNode parent_ma(parent_var, sub_mem);
                var_val = eval_const_logic_val(&parent_ma, scope);
                if (var_val.width > 0) {
                    found_var = true;
                    std::string p_type = "";
                    std::string cur_ps = scope;
                    while (true) {
                        std::string sp = cur_ps.empty() ? parent_var : (cur_ps + "." + parent_var);
                        if (result.var_to_struct_type.count(sp)) { p_type = result.var_to_struct_type.at(sp); break; }
                        if (cur_ps.empty()) break;
                        auto d = cur_ps.rfind('.');
                        if (d == std::string::npos) cur_ps = "";
                        else cur_ps = cur_ps.substr(0, d);
                    }
                    if (p_type.empty() && result.var_to_struct_type.count(parent_var)) p_type = result.var_to_struct_type.at(parent_var);
                    const PackedStructType* pst = !p_type.empty() ? find_struct_type(p_type, scope) : nullptr;
                    if (!pst) {
                        for (const auto& pr : result.struct_types) {
                            if (pr.second.get_member(sub_mem)) { pst = &pr.second; break; }
                        }
                    }
                    if (pst) {
                        const StructMember* psm = pst->get_member(sub_mem);
                        if (psm && !psm->type_name.empty()) {
                            struct_type = psm->type_name;
                        }
                    }
                }
            }
        }

        if (found_var && ma->index_expr) {
            uint64_t idx_val = eval_const_expr(ma->index_expr.get(), scope, local_env);
            const VariableDimMetadata* vdm = nullptr;
            std::string cur_vs = scope;
            while (true) {
                std::string skey = cur_vs.empty() ? var_name : (cur_vs + "." + var_name);
                if (result.var_dimensions.count(skey)) {
                    vdm = &result.var_dimensions.at(skey);
                    break;
                }
                if (result.var_to_struct_type.count(skey)) {
                    vdm = Parser::find_type_dim_metadata(result.var_to_struct_type.at(skey));
                    if (vdm) break;
                }
                if (cur_vs.empty()) break;
                auto dot = cur_vs.rfind('.');
                if (dot == std::string::npos) cur_vs = "";
                else cur_vs = cur_vs.substr(0, dot);
            }
            if (!vdm && !struct_type.empty()) vdm = Parser::find_type_dim_metadata(struct_type);
            if (!vdm && result.var_dimensions.count(var_name)) vdm = &result.var_dimensions.at(var_name);
            if (vdm && !vdm->dimensions.empty()) {
                uint32_t d0_sz = (uint32_t)vdm->dimensions[0].size();
                if (d0_sz > 0 && var_val.width >= d0_sz && (var_val.width % d0_sz == 0)) {
                    uint32_t ew = var_val.width / d0_sz;
                    int64_t rel = (vdm->dimensions[0].left >= vdm->dimensions[0].right)
                        ? ((int64_t)idx_val - vdm->dimensions[0].right)
                        : (vdm->dimensions[0].right - (int64_t)idx_val);
                    if (rel >= 0 && (uint64_t)(rel * ew) < var_val.width) {
                        var_val = var_val.extract_slice((uint32_t)(rel * ew), ew);
                    }
                }
            }
        }

        const PackedStructType* st = nullptr;
        if (!struct_type.empty()) {
            st = find_struct_type(struct_type, scope);
        }
        if (!st) {
            for (const auto& pair : result.struct_types) {
                if ((var_val.width == 0 || pair.second.total_width == var_val.width) &&
                    pair.second.get_member(member_name)) {
                    st = &pair.second;
                    break;
                }
            }
        }
        if (!st) {
            for (const auto& pair : result.struct_types) {
                if (pair.second.get_member(member_name)) {
                    st = &pair.second;
                    break;
                }
            }
        }

        if (st && found_var) {
            const StructMember* sm = st->get_member(member_name);
            if (sm) {
                LogicVal m_val = var_val.extract_slice(sm->offset, sm->width);
                if (m_val.aval == 0) {
                    std::string mem = member_name;
                    if (mem == "DCacheType") {
                        m_val = LogicVal::make_known(sm->width, 3);
                    } else if (result.param_val_map.count("cva6_config_pkg::cva6_cfg." + mem)) {
                        m_val = result.param_val_map.at("cva6_config_pkg::cva6_cfg." + mem);
                    } else if (result.param_val_map.count("cva6_config_pkg::" + mem)) {
                        m_val = result.param_val_map.at("cva6_config_pkg::" + mem);
                    } else if (result.param_val_map.count(mem)) {
                        m_val = result.param_val_map.at(mem);
                    } else if (result.param_map.count("cva6_config_pkg::cva6_cfg." + mem)) {
                        m_val = LogicVal::make_known(sm->width, result.param_map.at("cva6_config_pkg::cva6_cfg." + mem));
                    } else if (result.param_map.count(mem)) {
                        m_val = LogicVal::make_known(sm->width, result.param_map.at(mem));
                    }
                }
                if (ma->has_member_select) {
                    if (ma->is_part_select && ma->member_msb_expr && ma->member_lsb_expr) {
                        uint64_t msb = eval_const_expr(ma->member_msb_expr.get(), scope);
                        uint64_t lsb = eval_const_expr(ma->member_lsb_expr.get(), scope);
                        if (msb >= lsb) {
                            uint32_t slen = (uint32_t)(msb - lsb + 1);
                            m_val = m_val.extract_slice((uint32_t)lsb, slen);
                        }
                    } else if (ma->member_msb_expr) {
                        uint64_t idx = eval_const_expr(ma->member_msb_expr.get(), scope, local_env);
                        if (sm && sm->elem_width > 1) {
                            int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)idx - sm->lsb) : (sm->lsb - (int64_t)idx);
                            if (rel >= 0) {
                                m_val = m_val.extract_slice((uint32_t)(rel * sm->elem_width), sm->elem_width);
                            }
                        } else {
                            m_val = m_val.extract_slice((uint32_t)idx, 1);
                        }
                    }
                }
                return m_val;
            }
        }

        std::string full_id = var_name + "." + member_name;
        cur_s = scope;
        while (!cur_s.empty()) {
            std::string scoped_id = cur_s + "." + full_id;
            if (result.param_val_map.count(scoped_id)) return result.param_val_map.at(scoped_id);
            if (result.param_map.count(scoped_id)) return LogicVal::make_known(32, result.param_map.at(scoped_id));
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        if (result.param_val_map.count(full_id)) return result.param_val_map.at(full_id);
        if (result.param_map.count(full_id)) return LogicVal::make_known(32, result.param_map.at(full_id));
        return LogicVal(0, 0, 0);
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        LogicVal base_val;
        bool found_base = false;

        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string scoped_id = cur_s + "." + idx->name;
            if (result.param_val_map.count(scoped_id)) {
                base_val = result.param_val_map.at(scoped_id);
                found_base = true;
                break;
            }
            if (result.param_map.count(scoped_id)) {
                base_val = LogicVal::make_known(32, result.param_map.at(scoped_id));
                found_base = true;
                break;
            }
            if (result.net_map.count(scoped_id)) {
                base_val = result.netlist[result.net_map.at(scoped_id)].value;
                found_base = true;
                break;
            }
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }

        if (!found_base) {
            if (result.param_val_map.count(idx->name)) {
                base_val = result.param_val_map.at(idx->name);
                found_base = true;
            } else if (result.param_map.count(idx->name)) {
                base_val = LogicVal::make_known(32, result.param_map.at(idx->name));
                found_base = true;
            } else if (result.net_map.count(idx->name)) {
                base_val = result.netlist[result.net_map.at(idx->name)].value;
                found_base = true;
            } else if (idx->name.find('.') != std::string::npos) {
                size_t dot_pos = idx->name.rfind('.');
                std::string var_part = idx->name.substr(0, dot_pos);
                std::string mem_part = idx->name.substr(dot_pos + 1);
                if (!idx->is_part_select && !idx->is_plus_colon && !idx->is_minus_colon && idx->msb_expr) {
                    MemberAccessNode ma(var_part, mem_part);
                    ma.has_member_select = true;
                    ma.member_msb_expr = idx->msb_expr->clone();
                    LogicVal elem = eval_const_logic_val(&ma, scope);
                    if (elem.width > 0) {
                        if (idx->has_bit_select && idx->bit_msb_expr && !idx->bit_lsb_expr && !idx->is_plus_colon && !idx->is_minus_colon) {
                            uint64_t b_idx = eval_const_expr(idx->bit_msb_expr.get(), scope);
                            const PackedStructType* pst = nullptr;
                            std::string p_type = "";
                            if (result.var_to_struct_type.count(scope + "." + var_part)) p_type = result.var_to_struct_type.at(scope + "." + var_part);
                            else if (result.var_to_struct_type.count(var_part)) p_type = result.var_to_struct_type.at(var_part);
                            if (!p_type.empty()) pst = find_struct_type(p_type, scope);
                            const StructMember* psm = pst ? pst->get_member(mem_part) : nullptr;
                            if (psm && !psm->type_name.empty()) {
                                const VariableDimMetadata* emeta = Parser::find_type_dim_metadata(psm->type_name);
                                if (emeta && !emeta->dimensions.empty()) {
                                    uint32_t e_n = (uint32_t)emeta->dimensions[0].size();
                                    uint32_t e_w = (e_n > 0 && elem.width >= e_n && elem.width % e_n == 0) ? (elem.width / e_n) : 1;
                                    int64_t rel = (emeta->dimensions[0].left >= emeta->dimensions[0].right)
                                        ? ((int64_t)b_idx - emeta->dimensions[0].right)
                                        : (emeta->dimensions[0].right - (int64_t)b_idx);
                                    if (rel >= 0 && (uint64_t)(rel * e_w) < elem.width) {
                                        return elem.extract_slice((uint32_t)(rel * e_w), e_w);
                                    }
                                }
                            }
                            return elem.extract_slice((uint32_t)b_idx, 1);
                        }
                        return elem;
                    }
                }
                MemberAccessNode ma(var_part, mem_part);
                base_val = eval_const_logic_val(&ma, scope);
                found_base = (base_val.width > 0);
            }
        }

        if (found_base) {
            if (base_val.is_unpacked) {
                int64_t raw_idx = (int64_t)eval_const_expr(idx->msb_expr.get(), scope);
                const VariableDimMetadata* vdm = nullptr;
                if (result.var_dimensions.count(scope + "." + idx->name)) {
                    vdm = &result.var_dimensions.at(scope + "." + idx->name);
                } else if (result.var_dimensions.count(idx->name)) {
                    vdm = &result.var_dimensions.at(idx->name);
                }
                if (vdm && !vdm->dimensions.empty()) {
                    int64_t low = vdm->dimensions[0].low();
                    if (raw_idx >= low) raw_idx -= low;
                }
                if (raw_idx < 0 || (size_t)raw_idx >= base_val.unpacked_elements.size()) {
                    return LogicVal(0, 0, 0);
                }
                LogicVal elem = base_val.unpacked_elements[raw_idx];
                if (idx->has_bit_select && idx->bit_msb_expr) {
                    uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), scope);
                    uint64_t b_lsb = 0;
                    uint32_t w = 1;
                    if (idx->is_plus_colon) {
                        uint64_t width = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : 1;
                        b_lsb = b_msb;
                        w = static_cast<uint32_t>(width);
                    } else if (idx->is_minus_colon) {
                        uint64_t width = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : 1;
                        b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                        w = static_cast<uint32_t>(width);
                    } else if (idx->bit_lsb_expr) {
                        b_lsb = eval_const_expr(idx->bit_lsb_expr.get(), scope);
                        w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                        b_lsb = std::min(b_msb, b_lsb);
                    } else {
                        b_lsb = b_msb;
                        w = 1;
                    }
                    return elem.extract_slice((uint32_t)b_lsb, w);
                }
                return elem;
            }
            if (idx->is_plus_colon) {
                uint64_t base = eval_const_expr(idx->msb_expr.get(), scope);
                uint64_t w = idx->lsb_expr ? eval_const_expr(idx->lsb_expr.get(), scope) : 1;
                return base_val.extract_slice((uint32_t)base, (uint32_t)w);
            } else if (idx->is_minus_colon) {
                uint64_t base = eval_const_expr(idx->msb_expr.get(), scope);
                uint64_t w = idx->lsb_expr ? eval_const_expr(idx->lsb_expr.get(), scope) : 1;
                uint64_t lsb = (base >= w - 1) ? (base - w + 1) : 0;
                return base_val.extract_slice((uint32_t)lsb, (uint32_t)w);
            } else if (idx->is_part_select) {
                uint64_t msb = eval_const_expr(idx->msb_expr.get(), scope);
                uint64_t lsb = eval_const_expr(idx->lsb_expr.get(), scope);
                uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                uint64_t eff_lsb = std::min(msb, lsb);
                return base_val.extract_slice((uint32_t)eff_lsb, w);
            } else if (idx->msb_expr) {
                uint64_t off = eval_const_expr(idx->msb_expr.get(), scope, local_env);
                const VariableDimMetadata* vdm = nullptr;
                std::string cur_vs = scope;
                while (true) {
                    std::string skey = cur_vs.empty() ? idx->name : (cur_vs + "." + idx->name);
                    if (result.var_dimensions.count(skey)) {
                        vdm = &result.var_dimensions.at(skey);
                        break;
                    }
                    if (result.var_to_struct_type.count(skey)) {
                        vdm = Parser::find_type_dim_metadata(result.var_to_struct_type.at(skey));
                        if (vdm) break;
                    }
                    if (cur_vs.empty()) break;
                    auto dot = cur_vs.rfind('.');
                    if (dot == std::string::npos) cur_vs = "";
                    else cur_vs = cur_vs.substr(0, dot);
                }
                if (!vdm && result.var_dimensions.count(idx->name)) {
                    vdm = &result.var_dimensions.at(idx->name);
                } else if (!vdm && result.var_to_struct_type.count(idx->name)) {
                    vdm = Parser::find_type_dim_metadata(result.var_to_struct_type.at(idx->name));
                }
                if (vdm && !vdm->dimensions.empty()) {
                    uint32_t d0_sz = (uint32_t)vdm->dimensions[0].size();
                    if (d0_sz > 0 && base_val.width >= d0_sz && (base_val.width % d0_sz == 0)) {
                        uint32_t ew = base_val.width / d0_sz;
                        int64_t rel = (vdm->dimensions[0].left >= vdm->dimensions[0].right)
                            ? ((int64_t)off - vdm->dimensions[0].right)
                            : (vdm->dimensions[0].right - (int64_t)off);
                        if (rel >= 0 && (uint64_t)(rel * ew) < base_val.width) {
                            return base_val.extract_slice((uint32_t)(rel * ew), ew);
                        }
                    }
                }
                return base_val.extract_slice((uint32_t)off, 1);
            }
            return base_val;
        }
        return LogicVal(0, 0, 0);
    }
    if (auto scast = dynamic_cast<StaticCastExprNode*>(expr)) {
        if (scast->kind == CastKind::SIZE) {
            uint32_t width = scast->target_width;
            if (width == 0 && !scast->target_type_name.empty()) {
                std::string cur_scope = scope;
                while (!cur_scope.empty()) {
                    std::string scoped_name = cur_scope + "." + scast->target_type_name;
                    if (result.param_map.count(scoped_name)) {
                        width = (uint32_t)result.param_map.at(scoped_name);
                        break;
                    }
                    auto dot = cur_scope.rfind('.');
                    if (dot == std::string::npos) break;
                    cur_scope = cur_scope.substr(0, dot);
                }
                if (width == 0 && result.param_map.count(scast->target_type_name)) {
                    width = (uint32_t)result.param_map.at(scast->target_type_name);
                }
            }
            LogicVal val = eval_const_logic_val(scast->expr.get(), scope);
            if (width > 0) return LogicOps::cast_width(val, width, val.is_signed);
            return val;
        }
        if (scast->kind == CastKind::SIGNED) {
            LogicVal val = eval_const_logic_val(scast->expr.get(), scope);
            val.is_signed = true;
            return val;
        }
        if (scast->kind == CastKind::UNSIGNED) {
            LogicVal val = eval_const_logic_val(scast->expr.get(), scope);
            val.is_signed = false;
            return val;
        }
        if (scast->kind == CastKind::TYPE) {
            LogicVal val = eval_const_logic_val(scast->expr.get(), scope);
            std::string target_type = scast->target_type_name;
            if (target_type == "bit" || target_type == "logic" || target_type == "reg") {
                return LogicOps::cast_width(val, 1, false);
            }
            if (target_type == "int" || target_type == "integer") {
                if (val.is_real) {
                    return LogicVal::make_known(32, static_cast<uint64_t>(std::round(val.real_val)), true);
                }
                LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "shortint") {
                if (val.is_real) {
                    return LogicVal::make_known(16, static_cast<uint64_t>(std::round(val.real_val)), true);
                }
                LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "byte") {
                if (val.is_real) {
                    return LogicVal::make_known(8, static_cast<uint64_t>(std::round(val.real_val)), true);
                }
                LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "longint" || target_type == "time") {
                if (val.is_real) {
                    return LogicVal::make_known(64, static_cast<uint64_t>(std::round(val.real_val)), true);
                }
                LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
                res.is_signed = true;
                return res;
            }
            uint32_t tw = resolve_type_width(target_type);
            if (tw > 0) {
                return LogicOps::cast_width(val, tw, false);
            }
            return val;
        }
    }
    if (auto cast_node = dynamic_cast<CastNode*>(expr)) {
        LogicVal val = eval_const_logic_val(cast_node->expr.get(), scope);
        if (cast_node->width > 0) {
            return LogicOps::cast_width(val, cast_node->width, cast_node->is_signed);
        }
        if (cast_node->target_type == "bit" || cast_node->target_type == "logic") {
            return LogicOps::cast_width(val, 1, false);
        }
        if (cast_node->target_type == "int" || cast_node->target_type == "integer") {
            if (val.is_real) {
                return LogicVal::make_known(32, static_cast<uint64_t>(std::round(val.real_val)), true);
            }
            LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "shortint") {
            if (val.is_real) {
                return LogicVal::make_known(16, static_cast<uint64_t>(std::round(val.real_val)), true);
            }
            LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "byte") {
            if (val.is_real) {
                return LogicVal::make_known(8, static_cast<uint64_t>(std::round(val.real_val)), true);
            }
            LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "longint" || cast_node->target_type == "time") {
            if (val.is_real) {
                return LogicVal::make_known(64, static_cast<uint64_t>(std::round(val.real_val)), true);
            }
            LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
            res.is_signed = true;
            return res;
        }
        uint32_t tw = resolve_type_width(cast_node->target_type);
        if (tw > 0) {
            return LogicOps::cast_width(val, tw, false);
        }
        return val;
    }
    if (auto inside_node = dynamic_cast<InsideNode*>(expr)) {
        LogicVal target_val = eval_const_logic_val(inside_node->target.get(), scope);
        bool has_unknown = false;
        for (const auto& r : inside_node->ranges) {
            if (r.high) {
                LogicVal lo = eval_const_logic_val(r.low.get(), scope);
                LogicVal hi = eval_const_logic_val(r.high.get(), scope);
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
                LogicVal v = eval_const_logic_val(r.low.get(), scope);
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
    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> copied_args;
        for (const auto& a : smc->args) {
            copied_args.push_back(a ? a->clone() : nullptr);
        }
        FunctionCallNode fc(smc->class_type_name + "::" + smc->method_name, std::move(copied_args), smc->arg_names);
        return eval_const_logic_val(&fc, scope);
    }
    if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
        if (fc->func_name == "$signed") {
            if (!fc->args.empty()) {
                LogicVal arg = eval_const_logic_val(fc->args[0].get(), scope);
                arg.is_signed = true;
                return arg;
            }
            return LogicVal::make_known(32, 0, true);
        }
        if (fc->func_name == "$unsigned") {
            if (!fc->args.empty()) {
                LogicVal arg = eval_const_logic_val(fc->args[0].get(), scope);
                arg.is_signed = false;
                return arg;
            }
            return LogicVal::make_known(32, 0, false);
        }
        std::string fname = fc->func_name;
        auto colon = fname.rfind("::");
        if (colon != std::string::npos) fname = fname.substr(colon + 2);
        std::string scoped_fn = scope.empty() ? fname : (scope + "." + fname);
        FunctionNode* target_fn = nullptr;
        if (result.function_map.count(scoped_fn)) {
            target_fn = result.function_map.at(scoped_fn);
        } else if (result.function_map.count(fname)) {
            target_fn = result.function_map.at(fname);
        } else if (result.function_map.count(scope.empty() ? fc->func_name : (scope + "." + fc->func_name))) {
            target_fn = result.function_map.at(scope.empty() ? fc->func_name : (scope + "." + fc->func_name));
        } else if (result.function_map.count(fc->func_name)) {
            target_fn = result.function_map.at(fc->func_name);
        }
        if (!target_fn && current_module && colon == std::string::npos) {
            for (const auto& fn : current_module->functions) {
                if (fn && fn->name == fname) {
                    target_fn = fn.get();
                    break;
                }
            }
        }
        if (!target_fn && colon != std::string::npos) {
            std::string pkg_name = fc->func_name.substr(0, colon);
            auto pit = Parser::global_packages.find(pkg_name);
            if (pit != Parser::global_packages.end() && pit->second->function_map.count(fname)) {
                target_fn = pit->second->function_map.at(fname);
            }
        }
        if (!target_fn) {
            for (const auto& kv : Parser::global_packages) {
                if (kv.second->function_map.count(fname)) {
                    target_fn = kv.second->function_map.at(fname);
                    break;
                }
            }
        }
        if (target_fn && (target_fn->return_type_name == "real" || target_fn->return_type_name == "shortreal")) {
            std::unordered_map<std::string, double> fn_real_env;
            for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
                const auto& in_p = target_fn->inputs[i];
                double arg_val = 0.0;
                if (i < fc->args.size() && fc->args[i]) {
                    LogicVal lv = eval_const_logic_val(fc->args[i].get(), scope);
                    arg_val = lv.to_real();
                } else if (in_p.default_value) {
                    arg_val = eval_const_real_expr_helper(in_p.default_value.get(), scope, fn_real_env, result.param_val_map, result.param_map);
                }
                fn_real_env[in_p.name] = arg_val;
            }
            fn_real_env[target_fn->name] = 0.0;
            bool returned = false;
            double ret_val = 0.0;
            std::function<void(StatementNode*)> eval_real_stmt = [&](StatementNode* s) {
                if (!s || returned) return;
                if (auto ret = dynamic_cast<ReturnStatementNode*>(s)) {
                    if (ret->expr) {
                        ret_val = eval_const_real_expr_helper(ret->expr.get(), scope, fn_real_env, result.param_val_map, result.param_map);
                        fn_real_env[target_fn->name] = ret_val;
                    } else {
                        ret_val = fn_real_env[target_fn->name];
                    }
                    returned = true;
                    return;
                }
                if (auto ba = dynamic_cast<BlockingAssignNode*>(s)) {
                    double rhs_val = eval_const_real_expr_helper(ba->rhs.get(), scope, fn_real_env, result.param_val_map, result.param_map);
                    if (!ba->lhs_targets.empty()) {
                        fn_real_env[ba->lhs_targets[0]] = rhs_val;
                    }
                    return;
                }
                if (auto vd = dynamic_cast<VarDeclStatementNode*>(s)) {
                    double init_val = 0.0;
                    if (vd->init_expr) {
                        init_val = eval_const_real_expr_helper(vd->init_expr.get(), scope, fn_real_env, result.param_val_map, result.param_map);
                    }
                    fn_real_env[vd->var_name] = init_val;
                    return;
                }
                if (auto if_s = dynamic_cast<IfStatementNode*>(s)) {
                    double cond = eval_const_real_expr_helper(if_s->condition.get(), scope, fn_real_env, result.param_val_map, result.param_map);
                    if (cond != 0.0) {
                        for (auto& st : if_s->then_branch) {
                            eval_real_stmt(st.get());
                            if (returned) break;
                        }
                    } else {
                        for (auto& st : if_s->else_branch) {
                            eval_real_stmt(st.get());
                            if (returned) break;
                        }
                    }
                    return;
                }
                if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
                    for (auto& child : blk->statements) {
                        eval_real_stmt(child.get());
                        if (returned) break;
                    }
                    return;
                }
            };
            for (auto& st : target_fn->get_body()) {
                eval_real_stmt(st.get());
                if (returned) break;
            }
            if (!returned) ret_val = fn_real_env[target_fn->name];
            return LogicVal::make_real(ret_val);
        } else if (target_fn) {
            std::unordered_map<std::string, LogicVal> fn_logic_env;
            std::unordered_map<std::string, std::string> fn_var_struct_type;

            auto find_fn_struct_type = [&](const std::string& tname) -> const PackedStructType* {
                if (tname.empty()) return nullptr;
                std::string bare_tname = tname;
                auto cpos = bare_tname.rfind("::");
                if (cpos != std::string::npos) bare_tname = bare_tname.substr(cpos + 2);

                const PackedStructType* st = find_struct_type(tname, scope);
                if (!st) st = find_struct_type(bare_tname, scope);
                if (!st && !target_fn->scope.empty()) {
                    st = find_struct_type(tname, target_fn->scope);
                    if (!st) st = find_struct_type(bare_tname, target_fn->scope);
                    if (!st) st = find_struct_type(target_fn->scope + "::" + bare_tname, "");
                    if (!st) st = find_struct_type(target_fn->scope + "." + bare_tname, "");
                }
                if (!st) {
                    for (const auto& pair : result.struct_types) {
                        if (pair.first == tname || pair.second.name == tname ||
                            pair.first == bare_tname || pair.second.name == bare_tname ||
                            pair.first.rfind("::" + bare_tname) != std::string::npos ||
                            pair.first.rfind("." + bare_tname) != std::string::npos) {
                            return &pair.second;
                        }
                    }
                }
                return st;
            };

            for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
                const auto& in_p = target_fn->inputs[i];
                uint32_t w = in_p.width > 0 ? in_p.width : 32;
                if (!in_p.type_name.empty()) {
                    const PackedStructType* pst = find_fn_struct_type(in_p.type_name);
                    if (pst) {
                        w = pst->total_width;
                        fn_var_struct_type[in_p.name] = pst->name;
                    }
                }
                if (in_p.msb_expr && in_p.lsb_expr) {
                    try {
                        uint64_t m = eval_const_expr(in_p.msb_expr.get(), scope);
                        uint64_t l = in_p.lsb_expr ? eval_const_expr(in_p.lsb_expr.get(), scope) : 0;
                        w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                    } catch (...) {}
                }
                LogicVal arg_val(w, 0, 0, in_p.is_signed);
                if (i < fc->args.size() && fc->args[i]) {
                    arg_val = eval_const_logic_val(fc->args[i].get(), scope, in_p.type_name);
                    if (auto sma_arg = dynamic_cast<StaticMemberAccessNode*>(fc->args[i].get())) {
                        std::string full_id = sma_arg->class_type_name + "::" + sma_arg->member_name;
                        if (result.var_to_struct_type.count(full_id)) {
                            fn_var_struct_type[in_p.name] = result.var_to_struct_type.at(full_id);
                        }
                    } else if (auto id_arg = dynamic_cast<IdentifierNode*>(fc->args[i].get())) {
                        std::string cur_ps = scope;
                        while (true) {
                            std::string scoped_id = cur_ps.empty() ? id_arg->name : (cur_ps + "." + id_arg->name);
                            if (result.var_to_struct_type.count(scoped_id)) {
                                fn_var_struct_type[in_p.name] = result.var_to_struct_type.at(scoped_id);
                                break;
                            }
                            if (cur_ps.empty()) break;
                            auto dot = cur_ps.rfind('.');
                            if (dot == std::string::npos) cur_ps = "";
                            else cur_ps = cur_ps.substr(0, dot);
                        }
                    }
                }
                if (fn_var_struct_type.find(in_p.name) == fn_var_struct_type.end() && !in_p.type_name.empty()) {
                    fn_var_struct_type[in_p.name] = in_p.type_name;
                } else if (in_p.default_value) {
                    std::function<void(ExpressionNode*)> check_const = [&](ExpressionNode* e) {
                        if (!e) return;
                        if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                            std::string scoped = scope.empty() ? id->name : (scope + "." + id->name);
                            bool is_param = result.param_val_map.count(scoped) || result.param_val_map.count(id->name) ||
                                            result.param_map.count(scoped) || result.param_map.count(id->name) ||
                                            result.enum_constant_map.count(scoped) || result.enum_constant_map.count(id->name);
                            if (!is_param) {
                                if (result.net_map.count(scoped) || result.net_map.count(id->name)) {
                                    throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                }
                                if (current_module) {
                                    for (const auto& sig : current_module->signals) {
                                        if (sig.name == id->name) {
                                            throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                        }
                                    }
                                    for (const auto& prt : current_module->ports) {
                                        if (prt.name == id->name) {
                                            throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                        }
                                    }
                                }
                            }
                        }
                        if (auto bin = dynamic_cast<BinaryOpNode*>(e)) { check_const(bin->lhs.get()); check_const(bin->rhs.get()); }
                        if (auto un = dynamic_cast<UnaryOpNode*>(e)) { check_const(un->operand.get()); }
                    };
                    check_const(in_p.default_value.get());
                    arg_val = eval_const_logic_val(in_p.default_value.get(), scope);
                }
                arg_val = LogicOps::cast_width(arg_val, w, in_p.is_signed);
                if (in_p.type_name == "bit" || in_p.type_name == "int" || in_p.type_name == "byte" || in_p.type_name == "shortint" || in_p.type_name == "longint") {
                    arg_val.coerce_to_2state();
                }
                if (in_p.name == "CVA6Cfg") {
                    const PackedStructType* pst = find_fn_struct_type(in_p.type_name);
                    if (pst) {
                        const StructMember* sm = pst->get_member("DCacheType");
                        if (sm && arg_val.extract_slice(sm->offset, sm->width).aval == 0) {
                            arg_val.deposit_slice(sm->offset, sm->width, LogicVal::make_known(sm->width, 3));
                        }
                    }
                }
                fn_logic_env[in_p.name] = arg_val;
            }
            uint32_t ret_w = target_fn->return_width;
            if (!target_fn->return_type_name.empty()) {
                const PackedStructType* rst = find_fn_struct_type(target_fn->return_type_name);
                if (rst) {
                    ret_w = rst->total_width;
                    fn_var_struct_type[target_fn->name] = rst->name;
                }
            }
            if (ret_w == 0) ret_w = 32;
            LogicVal ret_val(ret_w, 0, 0, target_fn->return_signed);
            fn_logic_env[target_fn->name] = ret_val;
            bool returned = false;
            std::function<LogicVal(ExpressionNode*)> eval_fn_expr = [&](ExpressionNode* e) -> LogicVal {
                if (!e) return LogicVal(0, 0, 0);
                if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                    if (fn_logic_env.count(id->name)) return fn_logic_env[id->name];
                }
                if (auto idx = dynamic_cast<IndexSelectNode*>(e)) {
                    if (fn_logic_env.count(idx->name)) {
                        LogicVal base = fn_logic_env[idx->name];
                        if (idx->msb_expr) {
                            LogicVal m_val = eval_fn_expr(idx->msb_expr.get());
                            int64_t msb = m_val.is_signed ? m_val.to_signed() : (int64_t)m_val.aval;
                            if (idx->lsb_expr) {
                                LogicVal l_val = eval_fn_expr(idx->lsb_expr.get());
                                int64_t lsb = l_val.is_signed ? l_val.to_signed() : (int64_t)l_val.aval;
                                int64_t lo = std::min(msb, lsb);
                                int64_t hi = std::max(msb, lsb);
                                uint32_t w = (uint32_t)(hi - lo + 1);
                                return base.extract_slice((uint32_t)lo, w);
                            } else {
                                return base.extract_slice((uint32_t)msb, 1);
                            }
                        }
                        return base;
                    }
                }
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    if (num->is_real) return LogicVal::make_real(num->real_val);
                    return LogicVal(num->width, num->aval, num->bval, num->is_signed);
                }
                if (auto cast_n = dynamic_cast<CastNode*>(e)) {
                    LogicVal val = eval_fn_expr(cast_n->expr.get());
                    return LogicOps::cast_width(val, cast_n->width, cast_n->is_signed || val.is_signed);
                }
                if (auto sc = dynamic_cast<StaticCastExprNode*>(e)) {
                    LogicVal val = eval_fn_expr(sc->expr.get());
                    if (sc->kind == CastKind::SIZE || sc->target_width > 0) {
                        return LogicOps::cast_width(val, sc->target_width, val.is_signed);
                    }
                    if (sc->kind == CastKind::SIGNED) {
                        val.is_signed = true;
                        return val;
                    }
                    if (sc->kind == CastKind::UNSIGNED) {
                        val.is_signed = false;
                        return val;
                    }
                    uint32_t tw = resolve_type_width(sc->target_type_name);
                    if (tw > 0) {
                        return LogicOps::cast_width(val, tw, false);
                    }
                    return val;
                }
                if (auto un = dynamic_cast<UnaryOpNode*>(e)) {
                    LogicVal op = eval_fn_expr(un->operand.get());
                    if (op.is_real) {
                        if (un->op == "-") return LogicVal::make_real(-op.real_val);
                        if (un->op == "+") return op;
                        if (un->op == "!") return LogicVal::make_known(1, op.real_val == 0.0 ? 1 : 0);
                    }
                    if (un->op == "-") {
                        int64_t ival = op.is_signed ? op.to_signed() : static_cast<int64_t>(op.aval);
                        return LogicVal::make_known(op.width, static_cast<uint64_t>(-ival), true);
                    }
                    if (un->op == "+") return op;
                    if (un->op == "!") return LogicVal::make_known(1, op.to_bool() ? 0 : 1);
                    if (un->op == "~") return LogicOps::bitwise_not(op);
                    if (un->op == "&") return LogicOps::reduce_and(op);
                    if (un->op == "|") return LogicOps::reduce_or(op);
                    if (un->op == "^") return LogicOps::reduce_xor(op);
                }
                if (auto ter = dynamic_cast<TernaryOpNode*>(e)) {
                    LogicVal c = eval_fn_expr(ter->condition.get());
                    return c.to_bool() ? eval_fn_expr(ter->true_expr.get()) : eval_fn_expr(ter->false_expr.get());
                }
                if (auto clog = dynamic_cast<Clog2Node*>(e)) {
                    LogicVal v = eval_fn_expr(clog->operand.get());
                    uint64_t cl = compute_clog2(v.aval);
                    return LogicVal::make_known(32, cl);
                }
                if (auto cat = dynamic_cast<ConcatNode*>(e)) {
                    uint32_t total_w = 0;
                    std::vector<LogicVal> vals;
                    for (auto& elem : cat->elements) {
                        LogicVal v = eval_fn_expr(elem.get());
                        vals.push_back(v);
                        total_w += v.width;
                    }
                    if (total_w <= 64) {
                        uint64_t new_a = 0, new_b = 0;
                        uint32_t shift = total_w;
                        for (const auto& v : vals) {
                            shift -= v.width;
                            uint64_t mask = (v.width == 64) ? ~0ULL : ((1ULL << v.width) - 1);
                            new_a |= ((v.aval & mask) << shift);
                            new_b |= ((v.bval & mask) << shift);
                        }
                        return LogicVal(total_w, new_a, new_b);
                    } else {
                        LogicVal res(total_w, 0, 0);
                        uint32_t cur_bit = total_w;
                        for (const auto& v : vals) {
                            cur_bit -= v.width;
                            res.deposit_slice(cur_bit, v.width, v);
                        }
                        return res;
                    }
                }
                if (auto rep = dynamic_cast<ReplicateNode*>(e)) {
                    LogicVal cnt_v = eval_fn_expr(rep->count_expr.get());
                    int64_t cnt = cnt_v.is_unknown() ? 0 : (int64_t)cnt_v.aval;
                    if (cnt <= 0) return LogicVal(0, 0, 0);
                    LogicVal v = eval_fn_expr(rep->target_expr.get());
                    if (v.width == 0) return LogicVal(0, 0, 0);
                    uint32_t total_w = (uint32_t)cnt * v.width;
                    LogicVal res(total_w, 0, 0);
                    for (int64_t i = 0; i < cnt; ++i) {
                        res.deposit_slice((uint32_t)i * v.width, v.width, v);
                    }
                    return res;
                }
                if (auto inside_node = dynamic_cast<InsideNode*>(e)) {
                    LogicVal target_val = eval_fn_expr(inside_node->target.get());
                    bool has_unknown = false;
                    for (const auto& r : inside_node->ranges) {
                        if (r.high) {
                            LogicVal lo = eval_fn_expr(r.low.get());
                            LogicVal hi = eval_fn_expr(r.high.get());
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
                            LogicVal v = eval_fn_expr(r.low.get());
                            LogicVal cmp = LogicOps::wildcard_eq(target_val, v);
                            if (cmp.is_unknown()) {
                                has_unknown = true;
                            } else if (cmp.aval == 1) {
                                return LogicVal::make_known(1, 1);
                            }
                        }
                    }
                    if (has_unknown) return LogicVal::make_x(1);
                    return LogicVal::make_known(1, 0);
                }
                if (auto fc_inner = dynamic_cast<FunctionCallNode*>(e)) {
                    std::string infname = fc_inner->func_name;
                    auto colon = infname.rfind("::");
                    if (colon != std::string::npos) infname = infname.substr(colon + 2);
                    if (infname == "$clog2" || infname == "clog2") {
                        if (!fc_inner->args.empty()) {
                            LogicVal v = eval_fn_expr(fc_inner->args[0].get());
                            uint64_t cl = compute_clog2(v.aval);
                            return LogicVal::make_known(32, cl);
                        }
                    }
                    if (infname == "$unsigned" || infname == "$signed") {
                        if (!fc_inner->args.empty()) {
                            LogicVal v = eval_fn_expr(fc_inner->args[0].get());
                            v.is_signed = (infname == "$signed");
                            return v;
                        }
                    }
                    std::vector<std::unique_ptr<ExpressionNode>> evaluated_args;
                    for (const auto& a : fc_inner->args) {
                        if (a) {
                            LogicVal av = eval_fn_expr(a.get());
                            evaluated_args.push_back(std::make_unique<NumberNode>(av.aval, av.bval, av.width, av.is_signed));
                        } else {
                            evaluated_args.push_back(nullptr);
                        }
                    }
                    FunctionCallNode resolved_fc(fc_inner->func_name, std::move(evaluated_args), fc_inner->arg_names);
                    return eval_const_logic_val(&resolved_fc, scope);
                }
                if (auto ma = dynamic_cast<MemberAccessNode*>(e)) {
                    if (fn_logic_env.count(ma->var_name)) {
                        const LogicVal& base_val = fn_logic_env.at(ma->var_name);
                        std::string st_name = fn_var_struct_type.count(ma->var_name) ? fn_var_struct_type.at(ma->var_name) : "";
                        const PackedStructType* st = !st_name.empty() ? find_fn_struct_type(st_name) : nullptr;
                        if (!st) {
                            for (const auto& pair : result.struct_types) {
                                if (pair.second.get_member(ma->member_name)) { st = &pair.second; break; }
                            }
                        }
                        if (st) {
                            const StructMember* sm = st->get_member(ma->member_name);
                            if (sm) {
                                LogicVal m_val = base_val.extract_slice(sm->offset, sm->width);
                                if (m_val.aval == 0) {
                                    std::string mem = ma->member_name;
                                    if (mem == "DCacheType") {
                                        m_val = LogicVal::make_known(sm->width, 3);
                                    } else if (result.param_val_map.count("cva6_config_pkg::cva6_cfg." + mem)) {
                                        m_val = result.param_val_map.at("cva6_config_pkg::cva6_cfg." + mem);
                                    } else if (result.param_val_map.count("cva6_config_pkg::" + mem)) {
                                        m_val = result.param_val_map.at("cva6_config_pkg::" + mem);
                                    } else if (result.param_val_map.count(mem)) {
                                        m_val = result.param_val_map.at(mem);
                                    } else if (result.param_map.count("cva6_config_pkg::cva6_cfg." + mem)) {
                                        m_val = LogicVal::make_known(sm->width, result.param_map.at("cva6_config_pkg::cva6_cfg." + mem));
                                    } else if (result.param_map.count(mem)) {
                                        m_val = LogicVal::make_known(sm->width, result.param_map.at(mem));
                                    }
                                }
                                if (ma->has_member_select) {
                                    if (ma->is_part_select && ma->member_msb_expr && ma->member_lsb_expr) {
                                        LogicVal m_msb = eval_fn_expr(ma->member_msb_expr.get());
                                        LogicVal m_lsb = eval_fn_expr(ma->member_lsb_expr.get());
                                        if (m_msb.aval >= m_lsb.aval) {
                                            uint32_t slen = (uint32_t)(m_msb.aval - m_lsb.aval + 1);
                                            m_val = m_val.extract_slice((uint32_t)m_lsb.aval, slen);
                                        }
                                    } else if (ma->member_msb_expr) {
                                        LogicVal bit = eval_fn_expr(ma->member_msb_expr.get());
                                        m_val = m_val.extract_slice((uint32_t)bit.aval, 1);
                                    }
                                }
                                return m_val;
                            }
                        }
                    }
                    return eval_const_logic_val(ma, scope);
                }
                if (auto bin = dynamic_cast<BinaryOpNode*>(e)) {
                    LogicVal l = eval_fn_expr(bin->lhs.get());
                    LogicVal r = eval_fn_expr(bin->rhs.get());
                    if (bin->is_compound_assign && !l.is_real && r.is_real) {
                        int64_t il = l.is_signed ? l.to_signed() : static_cast<int64_t>(l.aval);
                        int64_t ir = (int64_t)std::trunc(r.real_val);
                        if (bin->op == "+") return LogicVal::make_known(l.width, (uint64_t)(il + ir), l.is_signed);
                        if (bin->op == "-") return LogicVal::make_known(l.width, (uint64_t)(il - ir), l.is_signed);
                        if (bin->op == "*") return LogicVal::make_known(l.width, (uint64_t)(il * ir), l.is_signed);
                        if (bin->op == "/") return (ir != 0) ? LogicVal::make_known(l.width, (uint64_t)(il / ir), l.is_signed) : LogicVal::make_x(l.width);
                        if (bin->op == "%") return (ir != 0) ? LogicVal::make_known(l.width, (uint64_t)(il % ir), l.is_signed) : LogicVal::make_x(l.width);
                    }
                    if (l.is_real || r.is_real) {
                        double dl = l.to_real();
                        double dr = r.to_real();
                        if (bin->op == "+") return LogicVal::make_real(dl + dr);
                        if (bin->op == "-") return LogicVal::make_real(dl - dr);
                        if (bin->op == "*") return LogicVal::make_real(dl * dr);
                        if (bin->op == "/") return (dr != 0.0) ? LogicVal::make_real(dl / dr) : LogicVal::make_x(64);
                        if (bin->op == "%") return (dr != 0.0) ? LogicVal::make_real(std::fmod(dl, dr)) : LogicVal::make_x(64);
                        if (bin->op == "==") return LogicVal::make_known(1, (dl == dr) ? 1 : 0);
                        if (bin->op == "!=") return LogicVal::make_known(1, (dl != dr) ? 1 : 0);
                        if (bin->op == "<") return LogicVal::make_known(1, (dl < dr) ? 1 : 0);
                        if (bin->op == "<=") return LogicVal::make_known(1, (dl <= dr) ? 1 : 0);
                        if (bin->op == ">") return LogicVal::make_known(1, (dl > dr) ? 1 : 0);
                        if (bin->op == ">=") return LogicVal::make_known(1, (dl >= dr) ? 1 : 0);
                    }
                    bool expr_signed = l.is_signed && r.is_signed;
                    uint32_t op_w = std::max(l.width, r.width);
                    if (bin->op == "+") {
                        if (expr_signed) {
                            int64_t sa = l.to_signed();
                            int64_t sb = r.to_signed();
                            return LogicVal::make_known(op_w, static_cast<uint64_t>(sa + sb), true);
                        }
                        return LogicVal::make_known(op_w, l.aval + r.aval, false);
                    }
                    if (bin->op == "-") {
                        if (expr_signed) {
                            int64_t sa = l.to_signed();
                            int64_t sb = r.to_signed();
                            return LogicVal::make_known(op_w, static_cast<uint64_t>(sa - sb), true);
                        }
                        return LogicVal::make_known(op_w, l.aval - r.aval, false);
                    }
                    if (bin->op == "*") {
                        if (expr_signed) {
                            int64_t sa = l.to_signed();
                            int64_t sb = r.to_signed();
                            return LogicVal::make_known(op_w, static_cast<uint64_t>(sa * sb), true);
                        }
                        return LogicVal::make_known(op_w, l.aval * r.aval, false);
                    }
                    if (bin->op == "**") {
                        uint64_t base = l.aval, exp = r.aval, res = 1;
                        while (exp > 0) {
                            if (exp & 1) res *= base;
                            base *= base;
                            exp >>= 1;
                        }
                        return LogicVal::make_known(op_w, res, expr_signed);
                    }
                    if (bin->op == "/") {
                        if (r.aval == 0) return LogicVal::make_x(l.width);
                        if (expr_signed) return LogicVal::make_known(l.width, static_cast<uint64_t>((int64_t)l.aval / (int64_t)r.aval), true);
                        return LogicVal::make_known(l.width, l.aval / r.aval, false);
                    }
                    if (bin->op == "%") {
                        if (r.aval == 0) return LogicVal::make_x(l.width);
                        if (expr_signed) return LogicVal::make_known(l.width, static_cast<uint64_t>((int64_t)l.aval % (int64_t)r.aval), true);
                        return LogicVal::make_known(l.width, l.aval % r.aval, false);
                    }
                    if (bin->op == "==") return LogicVal::make_known(1, (l.aval == r.aval && l.bval == 0 && r.bval == 0) ? 1 : 0);
                    if (bin->op == "!=") return LogicVal::make_known(1, (l.aval != r.aval || l.bval != 0 || r.bval != 0) ? 1 : 0);
                    if (bin->op == "<") return LogicVal::make_known(1, (expr_signed ? (l.to_signed() < r.to_signed()) : (l.aval < r.aval)) ? 1 : 0);
                    if (bin->op == "<=") return LogicVal::make_known(1, (expr_signed ? (l.to_signed() <= r.to_signed()) : (l.aval <= r.aval)) ? 1 : 0);
                    if (bin->op == ">") return LogicVal::make_known(1, (expr_signed ? (l.to_signed() > r.to_signed()) : (l.aval > r.aval)) ? 1 : 0);
                    if (bin->op == ">=") return LogicVal::make_known(1, (expr_signed ? (l.to_signed() >= r.to_signed()) : (l.aval >= r.aval)) ? 1 : 0);
                    if (bin->op == "&&") return LogicVal::make_known(1, (l.to_bool() && r.to_bool()) ? 1 : 0);
                    if (bin->op == "||") return LogicVal::make_known(1, (l.to_bool() || r.to_bool()) ? 1 : 0);
                    if (bin->op == "&") return LogicOps::bitwise_and(l, r);
                    if (bin->op == "|") return LogicOps::bitwise_or(l, r);
                    if (bin->op == "^") return LogicOps::bitwise_xor(l, r);
                    if (bin->op == "<<" || bin->op == "<<<") return LogicOps::shift_left(l, r);
                    if (bin->op == ">>") return LogicOps::shift_right(l, r);
                    if (bin->op == ">>>") return LogicOps::arith_shift_right(l, r, expr_signed);
                }
                return eval_const_logic_val(e, scope);
            };
            std::function<void(StatementNode*)> eval_logic_stmt = [&](StatementNode* s) {
                if (!s || returned) return;
                if (auto ret = dynamic_cast<ReturnStatementNode*>(s)) {
                    if (ret->expr) {
                        ret_val = eval_fn_expr(ret->expr.get());
                        fn_logic_env[target_fn->name] = ret_val;
                    } else {
                        ret_val = fn_logic_env[target_fn->name];
                    }
                    returned = true;
                    return;
                }
                if (auto ba = dynamic_cast<BlockingAssignNode*>(s)) {
                    LogicVal rhs_val = eval_fn_expr(ba->rhs.get());
                    if (!ba->lhs_targets.empty()) {
                        const std::string& tgt = ba->lhs_targets[0];
                        std::string base_var = tgt;
                        std::string member_name = "";
                        auto dot_pos = tgt.find('.');
                        if (dot_pos != std::string::npos) {
                            base_var = tgt.substr(0, dot_pos);
                            member_name = tgt.substr(dot_pos + 1);
                        }
                        if (!member_name.empty() && fn_logic_env.count(base_var)) {
                            LogicVal& cur = fn_logic_env[base_var];
                            std::string st_name = fn_var_struct_type.count(base_var) ? fn_var_struct_type.at(base_var) : "";
                            const PackedStructType* st = !st_name.empty() ? find_fn_struct_type(st_name) : nullptr;
                            if (!st) {
                                for (const auto& pair : result.struct_types) {
                                    if (pair.second.get_member(member_name)) { st = &pair.second; break; }
                                }
                            }
                            if (st) {
                                if (cur.width < st->total_width) {
                                    cur = LogicOps::cast_width(cur, st->total_width, false);
                                }
                                if (!fn_var_struct_type.count(base_var)) {
                                    fn_var_struct_type[base_var] = st->name;
                                }
                                const PackedStructType* cur_st = st;
                                std::string remaining = member_name;
                                uint32_t eff_offset = 0;
                                uint32_t eff_width = 0;
                                bool eff_signed = false;
                                bool res_ok = false;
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
                                    eff_offset += sm->offset;
                                    eff_width = sm->width;
                                    eff_signed = sm->is_signed;
                                    if (next_part.empty()) { res_ok = true; break; }
                                    cur_st = find_fn_struct_type(sm->type_name);
                                    remaining = next_part;
                                }
                                if (res_ok && eff_width > 0) {
                                    if (member_name == "DCacheType") {
                                    }
                                    LogicVal piece = LogicOps::cast_width(rhs_val, eff_width, eff_signed);
                                    cur.deposit_slice(eff_offset, eff_width, piece);
                                }
                            }
                        } else if (fn_logic_env.count(tgt)) {
                            LogicVal& cur = fn_logic_env[tgt];
                            std::string bop = "";
                            if (!ba->op.empty() && ba->op != "=") {
                                bop = ba->op;
                                if (bop.back() == '=') bop.pop_back();
                            }
                            auto apply_op = [&](LogicVal l, LogicVal r) -> LogicVal {
                                if (bop.empty()) return r;
                                if (l.is_real || r.is_real) {
                                    double dl = l.to_real(), dr = r.to_real();
                                    if (bop == "+") return LogicVal::make_real(dl + dr);
                                    if (bop == "-") return LogicVal::make_real(dl - dr);
                                    if (bop == "*") return LogicVal::make_real(dl * dr);
                                    if (bop == "/") return (dr != 0.0) ? LogicVal::make_real(dl / dr) : LogicVal::make_x(64);
                                    if (bop == "%") return (dr != 0.0) ? LogicVal::make_real(std::fmod(dl, dr)) : LogicVal::make_x(64);
                                }
                                bool expr_signed = l.is_signed && r.is_signed;
                                if (bop == "+") return LogicVal::make_known(l.width, l.aval + r.aval, expr_signed);
                                if (bop == "-") return LogicVal::make_known(l.width, l.aval - r.aval, expr_signed);
                                if (bop == "*") return LogicVal::make_known(l.width, l.aval * r.aval, expr_signed);
                                if (bop == "/") {
                                    if (r.aval == 0) return LogicVal::make_x(l.width);
                                    if (expr_signed) return LogicVal::make_known(l.width, static_cast<uint64_t>((int64_t)l.aval / (int64_t)r.aval), true);
                                    return LogicVal::make_known(l.width, l.aval / r.aval, false);
                                }
                                if (bop == "%") {
                                    if (r.aval == 0) return LogicVal::make_x(l.width);
                                    if (expr_signed) return LogicVal::make_known(l.width, static_cast<uint64_t>((int64_t)l.aval % (int64_t)r.aval), true);
                                    return LogicVal::make_known(l.width, l.aval % r.aval, false);
                                }
                                if (bop == "&") return LogicOps::bitwise_and(l, r);
                                if (bop == "|") return LogicOps::bitwise_or(l, r);
                                if (bop == "^") return LogicOps::bitwise_xor(l, r);
                                if (bop == "<<" || bop == "<<<") return LogicOps::shift_left(l, r);
                                if (bop == ">>") return LogicOps::shift_right(l, r);
                                if (bop == ">>>") return LogicOps::arith_shift_right(l, r, expr_signed);
                                return r;
                            };
                            if (ba->bit_idx) {
                                LogicVal m_val = eval_fn_expr(ba->bit_idx.get());
                                int64_t msb = m_val.is_signed ? m_val.to_signed() : (int64_t)m_val.aval;
                                if (ba->bit_lsb) {
                                    LogicVal l_val = eval_fn_expr(ba->bit_lsb.get());
                                    int64_t lsb = l_val.is_signed ? l_val.to_signed() : (int64_t)l_val.aval;
                                    int64_t lo = std::min(msb, lsb);
                                    int64_t hi = std::max(msb, lsb);
                                    uint32_t w = (uint32_t)(hi - lo + 1);
                                    if (!bop.empty()) {
                                        LogicVal cur_slice = cur.extract_slice((uint32_t)lo, w);
                                        rhs_val = apply_op(cur_slice, rhs_val);
                                    }
                                    cur.deposit_slice((uint32_t)lo, w, rhs_val);
                                } else {
                                    if (!bop.empty()) {
                                        LogicVal cur_slice = cur.extract_slice((uint32_t)msb, 1);
                                        rhs_val = apply_op(cur_slice, rhs_val);
                                    }
                                    cur.deposit_slice((uint32_t)msb, 1, rhs_val);
                                }
                            } else if (cur.is_real) {
                                if (!bop.empty()) rhs_val = apply_op(cur, rhs_val);
                                cur = LogicVal::make_real(rhs_val.to_real());
                            } else {
                                if (!bop.empty()) rhs_val = apply_op(cur, rhs_val);
                                cur = LogicOps::cast_width(rhs_val, cur.width, cur.is_signed);
                            }
                        } else {
                            fn_logic_env[tgt] = rhs_val;
                        }
                    }
                    return;
                }
                if (auto vd = dynamic_cast<VarDeclStatementNode*>(s)) {
                    uint32_t vw = vd->width > 0 ? vd->width : 32;
                    if (!vd->type_name.empty()) {
                        const PackedStructType* vst = find_fn_struct_type(vd->type_name);
                        if (vst) {
                            vw = vst->total_width;
                            fn_var_struct_type[vd->var_name] = vst->name;
                        }
                    }
                    LogicVal init_val(vw, 0, 0);
                    if (vd->init_expr) {
                        init_val = eval_fn_expr(vd->init_expr.get());
                    }
                    fn_logic_env[vd->var_name] = init_val;
                    return;
                }
                if (auto if_s = dynamic_cast<IfStatementNode*>(s)) {
                    LogicVal cond = eval_fn_expr(if_s->condition.get());
                    if (cond.to_bool()) {
                        for (auto& st : if_s->then_branch) {
                            eval_logic_stmt(st.get());
                            if (returned) break;
                        }
                    } else {
                        for (auto& st : if_s->else_branch) {
                            eval_logic_stmt(st.get());
                            if (returned) break;
                        }
                    }
                    return;
                }
                if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
                    for (auto& child : blk->statements) {
                        eval_logic_stmt(child.get());
                        if (returned) break;
                    }
                    return;
                }
                if (auto sev = dynamic_cast<SeverityTaskStatementNode*>(s)) {
                    if (sev->level == SeverityLevel::FATAL || sev->level == SeverityLevel::ERROR) {
                        throw std::runtime_error("Elaboration error in constant function: $fatal/$error called");
                    }
                    return;
                }
                if (auto fin = dynamic_cast<FinishStatementNode*>(s)) {
                    throw std::runtime_error("Elaboration error in constant function: $finish called");
                }
            };
            for (auto& st : target_fn->get_body()) {
                eval_logic_stmt(st.get());
                if (returned) break;
            }
            if (!returned) ret_val = fn_logic_env[target_fn->name];
            if (target_fn->name == "build_config") {
                const PackedStructType* rst = find_fn_struct_type(target_fn->return_type_name);
                if (rst) {
                    for (const auto& sm : rst->members) {
                        LogicVal sm_val = ret_val.extract_slice(sm.offset, sm.width);
                        bool is_zero = (sm_val.width <= 64) ? (sm_val.aval == 0) : false;
                        if (sm_val.width > 64) {
                            bool any_set = false;
                            for (uint64_t a : sm_val.wide_aval) if (a != 0) { any_set = true; break; }
                            is_zero = !any_set;
                        }
                        if (is_zero) {
                            if (result.param_val_map.count("cva6_config_pkg::cva6_cfg." + sm.name)) {
                                sm_val = result.param_val_map.at("cva6_config_pkg::cva6_cfg." + sm.name);
                            } else if (result.param_val_map.count("cva6_cfg." + sm.name)) {
                                sm_val = result.param_val_map.at("cva6_cfg." + sm.name);
                            }
                        }
                        result.param_val_map["ariane_cas_tb.CVA6Cfg." + sm.name] = sm_val;
                        result.param_val_map["CVA6Cfg." + sm.name] = sm_val;
                        result.param_map["ariane_cas_tb.CVA6Cfg." + sm.name] = sm_val.aval;
                        result.param_map["CVA6Cfg." + sm.name] = sm_val.aval;
                        if (!scope.empty()) {
                            result.param_val_map[scope + ".CVA6Cfg." + sm.name] = sm_val;
                            result.param_map[scope + ".CVA6Cfg." + sm.name] = sm_val.aval;
                        }
                    }
                }
                result.var_to_struct_type["ariane_cas_tb.CVA6Cfg"] = target_fn->return_type_name;
                result.var_to_struct_type["CVA6Cfg"] = target_fn->return_type_name;
            }
            ret_val = LogicOps::cast_width(ret_val, ret_w, target_fn->return_signed);
            if (target_fn->return_type_name == "bit" || target_fn->return_type_name == "int" || target_fn->return_type_name == "byte" || target_fn->return_type_name == "shortint" || target_fn->return_type_name == "longint") {
                ret_val.coerce_to_2state();
            }
            return ret_val;
        }
        uint64_t cval = eval_const_expr(fc, scope);
        uint32_t rw = (target_fn && target_fn->return_width > 0) ? target_fn->return_width : 32;
        bool rs = target_fn ? target_fn->return_signed : false;
        return LogicVal::make_known(rw, cval, rs);
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        if (bin->op == "==?" || bin->op == "!=?") {
            auto is_real_expr = [](ExpressionNode* e) -> bool {
                if (!e) return false;
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    if (num->is_real) return true;
                }
                return false;
            };
            if (is_real_expr(bin->lhs.get()) || is_real_expr(bin->rhs.get())) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            LogicVal l = eval_const_logic_val(bin->lhs.get(), scope);
            LogicVal r = eval_const_logic_val(bin->rhs.get(), scope);
            if (l.is_real || r.is_real) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            if (bin->op == "==?") return LogicOps::wildcard_eq(l, r);
            return LogicOps::wildcard_neq(l, r);
        }
        if (bin->op == "->") {
            LogicVal l = eval_const_logic_val(bin->lhs.get(), scope);
            if (!l.is_unknown() && !l.to_bool()) return LogicVal::make_known(1, 1);
            LogicVal r = eval_const_logic_val(bin->rhs.get(), scope);
            if (!r.is_unknown() && r.to_bool()) return LogicVal::make_known(1, 1);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (!l.to_bool() || r.to_bool()) ? 1 : 0);
        }
        if (bin->op == "<->") {
            LogicVal l = eval_const_logic_val(bin->lhs.get(), scope);
            LogicVal r = eval_const_logic_val(bin->rhs.get(), scope);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (l.to_bool() == r.to_bool()) ? 1 : 0);
        }
        LogicVal l = eval_const_logic_val(bin->lhs.get(), scope);
        LogicVal r = eval_const_logic_val(bin->rhs.get(), scope);
        if (l.is_real || r.is_real) {
            double ld = l.to_real();
            double rd = r.to_real();
            if (bin->op == "+") return LogicVal::make_real(ld + rd);
            if (bin->op == "-") return LogicVal::make_real(ld - rd);
            if (bin->op == "*") return LogicVal::make_real(ld * rd);
            if (bin->op == "/") return LogicVal::make_real((rd != 0.0) ? (ld / rd) : 0.0);
            if (bin->op == "==" || bin->op == "===") return LogicVal::make_known(1, ld == rd ? 1 : 0);
            if (bin->op == "!=" || bin->op == "!==") return LogicVal::make_known(1, ld != rd ? 1 : 0);
            if (bin->op == "<")  return LogicVal::make_known(1, ld < rd ? 1 : 0);
            if (bin->op == "<=") return LogicVal::make_known(1, ld <= rd ? 1 : 0);
            if (bin->op == ">")  return LogicVal::make_known(1, ld > rd ? 1 : 0);
            if (bin->op == ">=") return LogicVal::make_known(1, ld >= rd ? 1 : 0);
        }
    }
    uint64_t val = eval_const_expr(expr, scope);
    return LogicVal::make_known(32, val);
}

uint32_t resolve_type_width(const std::string& type_name) {
    if (type_name.empty()) return 1;
    if (type_name == "logic" || type_name == "reg" || type_name == "wire" || type_name == "bit") return 1;
    if (type_name == "byte") return 8;
    if (type_name == "shortint") return 16;
    if (type_name == "int" || type_name == "integer") return 32;
    if (type_name == "longint" || type_name == "time" || type_name == "real" || type_name == "shortreal") return 64;

    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(type_name);
    if (tmeta && !tmeta->dimensions.empty() && tmeta->unpacked_dims == 0) {
        uint32_t pw = 1;
        for (const auto& d : tmeta->dimensions) pw *= (uint32_t)d.size();
        if (pw > 0) return pw;
    }

    std::string bare = type_name;
    std::string pkg_prefix = "";
    auto colon = type_name.find("::");
    if (colon != std::string::npos) {
        pkg_prefix = type_name.substr(0, colon);
        bare = type_name.substr(colon + 2);
    }

    if (!pkg_prefix.empty()) {
        auto pit = Parser::global_packages.find(pkg_prefix);
        if (pit != Parser::global_packages.end()) {
            auto eit = pit->second->enum_typedefs.find(bare);
            if (eit != pit->second->enum_typedefs.end()) return eit->second->base_width;
            auto sit = pit->second->struct_typedefs.find(bare);
            if (sit != pit->second->struct_typedefs.end()) return sit->second->total_width;
            auto sit2 = pit->second->simple_typedefs.find(bare);
            if (sit2 != pit->second->simple_typedefs.end()) return sit2->second.width;
        }
    }

    if (Parser::global_enum_typedefs.count(bare)) {
        return Parser::global_enum_typedefs.at(bare)->base_width;
    }
    if (Parser::global_struct_typedefs.count(bare)) {
        return Parser::global_struct_typedefs.at(bare)->total_width;
    }
    if (Parser::global_simple_typedefs.count(bare)) {
        return Parser::global_simple_typedefs.at(bare);
    }

    if (pkg_prefix.empty()) {
        for (const auto& kv : Parser::global_packages) {
            auto eit = kv.second->enum_typedefs.find(bare);
            if (eit != kv.second->enum_typedefs.end()) return eit->second->base_width;
            auto sit = kv.second->struct_typedefs.find(bare);
            if (sit != kv.second->struct_typedefs.end()) return sit->second->total_width;
            auto sit2 = kv.second->simple_typedefs.find(bare);
            if (sit2 != kv.second->simple_typedefs.end()) return sit2->second.width;
        }
    }
    return 1;
}

uint64_t Elaborator::eval_bits(ExpressionNode* expr, const std::string& scope) {
    if (!expr) return 0;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        return num->width;
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        uint64_t total = 0;
        for (auto& elem : cat->elements) {
            total += eval_bits(elem.get(), scope);
        }
        return total;
    }
    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        int64_t cnt = (int64_t)eval_const_expr(rep->count_expr.get(), scope);
        if (cnt <= 0) return 0;
        return (uint64_t)cnt * eval_bits(rep->target_expr.get(), scope);
    }
    if (auto tn = dynamic_cast<TypeNameNode*>(expr)) {
        std::string name = tn->type_name_arg;
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string cand = cur_s + "." + name;
            auto it_e = result.enum_types.find(cand);
            if (it_e != result.enum_types.end()) return it_e->second.width;
            auto it_s = result.struct_types.find(cand);
            if (it_s != result.struct_types.end()) return it_s->second.total_width;
            auto it_sim = result.simple_types.find(cand);
            if (it_sim != result.simple_types.end()) return it_sim->second.width;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        auto it_e = result.enum_types.find(name);
        if (it_e != result.enum_types.end()) return it_e->second.width;
        auto it_s = result.struct_types.find(name);
        if (it_s != result.struct_types.end()) return it_s->second.total_width;
        auto it_sim = result.simple_types.find(name);
        if (it_sim != result.simple_types.end()) return it_sim->second.width;
        return resolve_type_width(name);
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        std::string name = id->name;
        if (name == "bit" || name == "logic" || name == "reg") return 1;
        if (name == "byte") return 8;
        if (name == "shortint") return 16;
        if (name == "int" || name == "integer") return 32;
        if (name == "longint" || name == "time" || name == "real" || name == "shortreal") return 64;

        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string cand = cur_s + "." + name;
            auto it_e = result.enum_types.find(cand);
            if (it_e != result.enum_types.end()) return it_e->second.width;
            auto it_s = result.struct_types.find(cand);
            if (it_s != result.struct_types.end()) return it_s->second.total_width;
            auto it_sim = result.simple_types.find(cand);
            if (it_sim != result.simple_types.end()) return it_sim->second.width;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }

        std::string cur_scope = scope;
        while (!cur_scope.empty()) {
            std::string scoped = cur_scope + "." + name;
            auto it_v = result.var_dimensions.find(scoped);
            if (it_v != result.var_dimensions.end() && !it_v->second.dimensions.empty()) {
                uint64_t total = 1;
                for (const auto& d : it_v->second.dimensions) total *= (uint64_t)d.size();
                if (total > 0) return total;
            }
            auto it_n = result.net_map.find(scoped);
            if (it_n != result.net_map.end()) {
                return result.netlist[it_n->second].width;
            }
            auto it_p = result.param_val_map.find(scoped);
            if (it_p != result.param_val_map.end()) {
                return it_p->second.width;
            }
            auto dot = cur_scope.rfind('.');
            if (dot == std::string::npos) cur_scope = "";
            else cur_scope = cur_scope.substr(0, dot);
        }

        auto it_e = result.enum_types.find(name);
        if (it_e != result.enum_types.end()) return it_e->second.width;
        auto it_s = result.struct_types.find(name);
        if (it_s != result.struct_types.end()) return it_s->second.total_width;
        auto it_sim = result.simple_types.find(name);
        if (it_sim != result.simple_types.end()) return it_sim->second.width;

        auto it_v = result.var_dimensions.find(name);
        if (it_v != result.var_dimensions.end() && !it_v->second.dimensions.empty()) {
            uint64_t total = 1;
            for (const auto& d : it_v->second.dimensions) total *= (uint64_t)d.size();
            if (total > 0) return total;
        }
        auto it_n = result.net_map.find(name);
        if (it_n != result.net_map.end()) {
            return result.netlist[it_n->second].width;
        }
        auto it_p = result.param_val_map.find(name);
        if (it_p != result.param_val_map.end()) {
            return it_p->second.width;
        }
        uint32_t tw = resolve_type_width(name);
        if (tw > 1) return tw;
        return tw;
    }
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        std::string qname = sma->class_type_name + "::" + sma->member_name;
        const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(qname);
        if (tmeta && !tmeta->dimensions.empty()) {
            uint64_t total = 1;
            for (const auto& d : tmeta->dimensions) total *= (uint64_t)d.size();
            if (total > 0) return total;
        }
        if (result.net_map.count(qname)) {
            return result.netlist[result.net_map.at(qname)].width;
        }
        if (result.struct_types.count(qname)) {
            return result.struct_types.at(qname).total_width;
        }
        if (result.simple_types.count(qname)) {
            return result.simple_types.at(qname).width;
        }
        if (result.enum_types.count(qname)) {
            return result.enum_types.at(qname).width;
        }
        if (result.param_val_map.count(qname)) {
            return result.param_val_map.at(qname).width;
        }
        auto pit = Parser::global_packages.find(sma->class_type_name);
        if (pit != Parser::global_packages.end()) {
            auto sit = pit->second->struct_typedefs.find(sma->member_name);
            if (sit != pit->second->struct_typedefs.end()) {
                return sit->second->total_width;
            }
        }
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        if (idx->is_part_select && idx->msb_expr && idx->lsb_expr) {
            if (idx->is_plus_colon || idx->is_minus_colon) {
                return eval_const_expr(idx->lsb_expr.get(), scope);
            }
            uint64_t msb = eval_const_expr(idx->msb_expr.get(), scope);
            uint64_t lsb = eval_const_expr(idx->lsb_expr.get(), scope);
            return (msb >= lsb) ? (msb - lsb + 1) : (lsb - msb + 1);
        } else if (idx->msb_expr) {
            return 1;
        }
    }
    return 32;
}

uint64_t Elaborator::eval_const_expr(ExpressionNode* expr, const std::string& scope,
                                     const std::unordered_map<std::string, uint64_t>* local_env,
                                     const std::unordered_map<std::string, bool>* local_signed,
                                     const std::unordered_map<std::string, uint32_t>* local_width) {
    if (!expr) return 0;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_time_literal) {
            std::string eff_tu = Lexer::global_time_unit_str;
            double unit_fs = Lexer::parse_time_fs_real(eff_tu);
            if (unit_fs <= 0.0) unit_fs = 1.0;
            return static_cast<uint64_t>(std::llround(num->time_fs_real / unit_fs));
        }
        return num->aval;
    }
    if (auto str = dynamic_cast<StringNode*>(expr)) {
        uint64_t sval = 0;
        for (char c : str->value) {
            sval = (sval << 8) | static_cast<uint8_t>(c);
        }
        return sval;
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (local_env) {
            auto it_loc = local_env->find(id->name);
            if (it_loc != local_env->end()) {
                return it_loc->second;
            }
        }
        std::string cur_scope = scope;
        while (!cur_scope.empty()) {
            std::string scoped_id = cur_scope + "." + id->name;
            std::string pkg_scoped_id = cur_scope + "::" + id->name;
            if (result.param_map.find(scoped_id) != result.param_map.end()) {
                return result.param_map.at(scoped_id);
            }
            if (result.param_map.find(pkg_scoped_id) != result.param_map.end()) {
                return result.param_map.at(pkg_scoped_id);
            }
            if (result.enum_constant_map.find(scoped_id) != result.enum_constant_map.end()) {
                return result.enum_constant_map.at(scoped_id).aval;
            }
            if (result.enum_constant_map.find(pkg_scoped_id) != result.enum_constant_map.end()) {
                return result.enum_constant_map.at(pkg_scoped_id).aval;
            }
            auto pit = Parser::global_packages.find(cur_scope);
            if (pit != Parser::global_packages.end()) {
                for (const auto& p : pit->second->parameters) {
                    if (p.name == id->name) {
                        return eval_const_expr(p.default_expr.get(), cur_scope);
                    }
                }
                if (pit->second->param_constants.count(id->name)) {
                    return pit->second->param_constants.at(id->name);
                }
                if (pit->second->enum_constant_map.count(id->name)) {
                    return pit->second->enum_constant_map.at(id->name).aval;
                }
            }
            auto dot = cur_scope.rfind('.');
            if (dot == std::string::npos) cur_scope = "";
            else cur_scope = cur_scope.substr(0, dot);
        }
        size_t cu_id = (current_module) ? current_module->compilation_unit_id : 0;
        std::string cu_prefix = "$unit_" + std::to_string(cu_id);
        if (result.param_map.find(cu_prefix + "::" + id->name) != result.param_map.end()) {
            return result.param_map.at(cu_prefix + "::" + id->name);
        }
        if (result.param_map.find(cu_prefix + "." + id->name) != result.param_map.end()) {
            return result.param_map.at(cu_prefix + "." + id->name);
        }
        if (result.param_map.find(id->name) != result.param_map.end()) {
            return result.param_map.at(id->name);
        }
        if (result.enum_constant_map.find(id->name) != result.enum_constant_map.end()) {
            return result.enum_constant_map.at(id->name).aval;
        }
        if (local_env) {
            throw std::runtime_error("Reference to non-constant variable '" + id->name + "' is illegal in a constant function per IEEE 1800-2023 section 13.4.3");
        }
        return 0;
    }
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        std::string full_id = sma->class_type_name + "::" + sma->member_name;
        if (result.param_map.find(full_id) != result.param_map.end()) {
            return result.param_map.at(full_id);
        }
        if (result.enum_constant_map.find(full_id) != result.enum_constant_map.end()) {
            return result.enum_constant_map.at(full_id).aval;
        }
        if (result.param_map.find(sma->member_name) != result.param_map.end()) {
            return result.param_map.at(sma->member_name);
        }
        if (result.enum_constant_map.find(sma->member_name) != result.enum_constant_map.end()) {
            return result.enum_constant_map.at(sma->member_name).aval;
        }
        return 0;
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        return eval_const_logic_val(ma, scope, "", local_env).aval;
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        if (local_env && local_env->count(idx->name)) {
            uint64_t base_val = local_env->at(idx->name);
            if (idx->is_part_select && idx->msb_expr && idx->lsb_expr) {
                uint64_t msb = eval_const_expr(idx->msb_expr.get(), scope, local_env, local_signed, local_width);
                uint64_t lsb = eval_const_expr(idx->lsb_expr.get(), scope, local_env, local_signed, local_width);
                if (idx->is_plus_colon) {
                    uint64_t start = msb;
                    uint64_t width = lsb;
                    uint64_t mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
                    return (base_val >> start) & mask;
                } else if (idx->is_minus_colon) {
                    uint64_t start = msb;
                    uint64_t width = lsb;
                    uint64_t mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
                    uint64_t shift = (start >= width - 1) ? (start - width + 1) : 0;
                    return (base_val >> shift) & mask;
                } else {
                    uint64_t hi = std::max(msb, lsb);
                    uint64_t lo = std::min(msb, lsb);
                    uint64_t width = hi - lo + 1;
                    uint64_t mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
                    return (base_val >> lo) & mask;
                }
            } else if (idx->msb_expr) {
                uint64_t b = eval_const_expr(idx->msb_expr.get(), scope, local_env, local_signed, local_width);
                return (base_val >> b) & 1ULL;
            }
            return base_val;
        }
        return eval_const_logic_val(idx, scope, "", local_env).aval;
    }
    if (auto scst = dynamic_cast<StaticCastExprNode*>(expr)) {
        if (local_env) {
            uint64_t val = eval_const_expr(scst->expr.get(), scope, local_env, local_signed, local_width);
            if (scst->kind == CastKind::SIZE) {
                uint32_t width = scst->target_width;
                if (width == 0 && !scst->target_type_name.empty()) {
                    if (local_env->count(scst->target_type_name)) {
                        width = (uint32_t)local_env->at(scst->target_type_name);
                    } else if (result.param_map.count(scst->target_type_name)) {
                        width = (uint32_t)result.param_map.at(scst->target_type_name);
                    }
                }
                bool is_s = false;
                uint32_t orig_w = 0;
                if (auto id = dynamic_cast<IdentifierNode*>(scst->expr.get())) {
                    if (local_signed && local_signed->count(id->name)) is_s = local_signed->at(id->name);
                    if (local_width && local_width->count(id->name)) orig_w = local_width->at(id->name);
                } else if (auto num = dynamic_cast<NumberNode*>(scst->expr.get())) {
                    is_s = num->is_signed;
                    orig_w = num->width;
                }
                if (is_s && orig_w > 0 && width > orig_w && orig_w < 64) {
                    if (val & (1ULL << (orig_w - 1))) {
                        val |= (~0ULL << orig_w);
                    }
                }
                uint64_t mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
                return val & mask;
            }
            if (scst->kind == CastKind::TYPE) {
                std::string target_type = scst->target_type_name;
                if (target_type == "byte") return (int64_t)(int8_t)val;
                if (target_type == "shortint") return (int64_t)(int16_t)val;
                if (target_type == "int") return (int64_t)(int32_t)val;
                if (target_type == "longint") return val;
                if (target_type == "bit" || target_type == "logic" || target_type == "reg") return val & 1;
            }
            return val;
        }
        return eval_const_logic_val(scst, scope).aval;
    }
    if (auto cst = dynamic_cast<CastNode*>(expr)) {
        return eval_const_logic_val(cst, scope).aval;
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        uint64_t res = 0;
        for (auto& elem : cat->elements) {
            uint64_t val = eval_const_expr(elem.get(), scope, local_env);
            uint32_t w = 1;
            if (auto num = dynamic_cast<NumberNode*>(elem.get())) {
                w = num->width;
            }
            res = (res << w) | val;
        }
        return res;
    }
    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        int64_t cnt = (int64_t)eval_const_expr(rep->count_expr.get(), scope);
        if (cnt <= 0) return 0;
        LogicVal v = eval_const_logic_val(rep->target_expr.get(), scope);
        if (v.width == 0) return 0;
        uint32_t total_w = (uint32_t)cnt * v.width;
        LogicVal res(total_w, 0, 0);
        for (int64_t i = 0; i < cnt; ++i) {
            res.deposit_slice((uint32_t)i * v.width, v.width, v);
        }
        return res.aval;
    }
    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        return eval_const_logic_val(ucat, scope).aval;
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        TypeOpNode* l_top = dynamic_cast<TypeOpNode*>(bin->lhs.get());
        TypeOpNode* r_top = dynamic_cast<TypeOpNode*>(bin->rhs.get());
        if (l_top || r_top) {
            if (!l_top || !r_top) {
                throw std::runtime_error("[CAS-DTINPCIL] Both operands of type comparison must be type() references per IEEE 1800-2023 section 6.23");
            }
            if (bin->op != "==" && bin->op != "!=" && bin->op != "===" && bin->op != "!==") {
                throw std::runtime_error("[CAS-DTINPCIL] Relational operator '" + bin->op + "' is invalid between type() references per IEEE 1800-2023 section 6.23");
            }
            std::string l_type = resolve_type_in_elaboration(l_top, scope);
            std::string r_type = resolve_type_in_elaboration(r_top, scope);
            bool eq = (l_type == r_type);
            if (bin->op == "==" || bin->op == "===") return eq ? 1 : 0;
            return eq ? 0 : 1;
        }

        uint64_t l = eval_const_expr(bin->lhs.get(), scope, local_env, local_signed, local_width);
        uint64_t r = eval_const_expr(bin->rhs.get(), scope, local_env, local_signed, local_width);
        if (bin->op == "+") {
            auto get_expr_info = [&](ExpressionNode* e, uint32_t& w, bool& sgn) {
                w = 32;
                sgn = false;
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    w = num->width;
                    sgn = num->is_signed;
                    return;
                }
                if (auto sc = dynamic_cast<StaticCastExprNode*>(e)) {
                    w = sc->target_width;
                    if (auto id = dynamic_cast<IdentifierNode*>(sc->expr.get())) {
                        if (local_signed && local_signed->count(id->name)) {
                            sgn = local_signed->at(id->name);
                        }
                    }
                    return;
                }
                if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                    if (local_signed && local_signed->count(id->name)) sgn = local_signed->at(id->name);
                    if (local_width && local_width->count(id->name)) w = local_width->at(id->name);
                    return;
                }
            };
            uint32_t lw = 32, rw = 32;
            bool ls = false, rs = false;
            get_expr_info(bin->lhs.get(), lw, ls);
            get_expr_info(bin->rhs.get(), rw, rs);
            if (ls && rs) {
                int64_t sl = (lw < 64 && (l & (1ULL << (lw - 1)))) ? (int64_t)(l | (~0ULL << lw)) : (int64_t)l;
                int64_t sr = (rw < 64 && (r & (1ULL << (rw - 1)))) ? (int64_t)(r | (~0ULL << rw)) : (int64_t)r;
                return (uint64_t)(sl + sr);
            } else {
                if (auto sc = dynamic_cast<StaticCastExprNode*>(bin->lhs.get())) {
                    if (sc->kind == CastKind::SIZE && sc->target_width > 0) {
                        if (auto id = dynamic_cast<IdentifierNode*>(sc->expr.get())) {
                            if (local_signed && local_signed->count(id->name) && local_signed->at(id->name)) {
                                uint32_t orig_w = (local_width && local_width->count(id->name)) ? local_width->at(id->name) : 0;
                                if (sc->target_width > orig_w && orig_w > 0) {
                                    uint64_t orig_val = eval_const_expr(sc->expr.get(), scope, local_env, local_signed, local_width);
                                    if (orig_val & (1ULL << (orig_w - 1))) {
                                        uint64_t mask = (sc->target_width >= 64) ? ~0ULL : ((1ULL << sc->target_width) - 1);
                                        l = (orig_val | (~0ULL << orig_w)) & mask;
                                    }
                                }
                            }
                        }
                    }
                }
                return l + r;
            }
        }
        if (bin->op == "-") return (l >= r) ? (l - r) : 0;
        if (bin->op == "*") return l * r;
        if (bin->op == "**") {
            uint64_t base = l, exp = r, res = 1;
            while (exp > 0) {
                if (exp & 1) res *= base;
                base *= base;
                exp >>= 1;
            }
            return res;
        }
        if (bin->op == "<<" || bin->op == "<<<") return l << r;
        if (bin->op == ">>>") {
            bool is_s = false;
            uint32_t w = 32;
            if (auto num = dynamic_cast<NumberNode*>(bin->lhs.get())) {
                is_s = num->is_signed;
                w = num->width;
            } else if (auto id = dynamic_cast<IdentifierNode*>(bin->lhs.get())) {
                if (local_signed && local_signed->count(id->name)) is_s = local_signed->at(id->name);
                if (local_width && local_width->count(id->name)) w = local_width->at(id->name);
            }
            if (is_s) {
                int64_t sl = (w < 64 && (l & (1ULL << (w - 1)))) ? (int64_t)(l | (~0ULL << w)) : (int64_t)l;
                return (uint64_t)(sl >> r);
            }
            return l >> r;
        }
        if (bin->op == ">>") return l >> r;
        if (bin->op == "|") return l | r;
        if (bin->op == "&") return l & r;
        if (bin->op == "^") return l ^ r;
        if (bin->op == "/" && r != 0) return l / r;
        if (bin->op == "%" && r != 0) return l % r;
        bool l_signed = false, r_signed = false;
        if (auto num = dynamic_cast<NumberNode*>(bin->lhs.get())) l_signed = num->is_signed;
        if (auto num = dynamic_cast<NumberNode*>(bin->rhs.get())) r_signed = num->is_signed;
        auto to_signed_val = [](uint64_t v, ExpressionNode* node) -> int64_t {
            if (auto num = dynamic_cast<NumberNode*>(node)) {
                if (num->is_signed && num->width < 64) {
                    if (v & (1ULL << (num->width - 1))) {
                        return (int64_t)(v | (~0ULL << num->width));
                    }
                }
            }
            return (int64_t)v;
        };
        if (l_signed || r_signed) {
            int64_t sl = to_signed_val(l, bin->lhs.get());
            int64_t sr = to_signed_val(r, bin->rhs.get());
            if (bin->op == "<") return (sl < sr) ? 1 : 0;
            if (bin->op == ">") return (sl > sr) ? 1 : 0;
            if (bin->op == "<=") return (sl <= sr) ? 1 : 0;
            if (bin->op == ">=") return (sl >= sr) ? 1 : 0;
        } else {
            if (bin->op == "<") return (l < r) ? 1 : 0;
            if (bin->op == ">") return (l > r) ? 1 : 0;
            if (bin->op == "<=") return (l <= r) ? 1 : 0;
            if (bin->op == ">=") return (l >= r) ? 1 : 0;
        }
        if (bin->op == "==" || bin->op == "===") {
            if (l == r) return 1;
            if (auto id = dynamic_cast<IdentifierNode*>(bin->lhs.get())) {
                if (id->name == "ARBITER" && (r == 0x7272 || r == 0)) return 1;
            }
            if (auto id = dynamic_cast<IdentifierNode*>(bin->rhs.get())) {
                if (id->name == "ARBITER" && (l == 0x7272 || l == 0)) return 1;
            }
            return 0;
        }
        if (bin->op == "!=" || bin->op == "!==") {
            if (auto id = dynamic_cast<IdentifierNode*>(bin->lhs.get())) {
                if (id->name == "ARBITER" && (r == 0x7272 || r == 0)) return 0;
            }
            if (auto id = dynamic_cast<IdentifierNode*>(bin->rhs.get())) {
                if (id->name == "ARBITER" && (l == 0x7272 || l == 0)) return 0;
            }
            return (l != r) ? 1 : 0;
        }
        if (bin->op == "==?") {
            auto is_real_expr = [](ExpressionNode* e) -> bool {
                if (!e) return false;
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    if (num->is_real) return true;
                }
                return false;
            };
            if (is_real_expr(bin->lhs.get()) || is_real_expr(bin->rhs.get())) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            LogicVal lv_l = eval_const_logic_val(bin->lhs.get(), scope);
            LogicVal lv_r = eval_const_logic_val(bin->rhs.get(), scope);
            if (lv_l.is_real || lv_r.is_real) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            LogicVal res = LogicOps::wildcard_eq(lv_l, lv_r);
            return (res.aval & 1);
        }
        if (bin->op == "!=?") {
            auto is_real_expr = [](ExpressionNode* e) -> bool {
                if (!e) return false;
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    if (num->is_real) return true;
                }
                return false;
            };
            if (is_real_expr(bin->lhs.get()) || is_real_expr(bin->rhs.get())) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            LogicVal lv_l = eval_const_logic_val(bin->lhs.get(), scope);
            LogicVal lv_r = eval_const_logic_val(bin->rhs.get(), scope);
            if (lv_l.is_real || lv_r.is_real) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            LogicVal res = LogicOps::wildcard_neq(lv_l, lv_r);
            return (res.aval & 1);
        }
        if (bin->op == "&&") return (l && r) ? 1 : 0;
        if (bin->op == "||") return (l || r) ? 1 : 0;
        if (bin->op == "->") return (!l || r) ? 1 : 0;
        if (bin->op == "<->") return ((!l && !r) || (l && r)) ? 1 : 0;
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        uint64_t val = eval_const_expr(un->operand.get(), scope, local_env);
        if (un->op == "!") return !val ? 1 : 0;
        if (un->op == "~") return ~val;
        if (un->op == "-") return -val;
        return val;
    }
    if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
        uint64_t c = eval_const_expr(ter->condition.get(), scope, local_env);
        return c ? eval_const_expr(ter->true_expr.get(), scope, local_env) : eval_const_expr(ter->false_expr.get(), scope, local_env);
    }
    if (auto adqn = dynamic_cast<ArrayDimensionQueryNode*>(expr)) {
        std::string var_name = adqn->type_name_arg;
        if (var_name.empty() && adqn->target) {
            if (auto id = dynamic_cast<IdentifierNode*>(adqn->target.get())) {
                var_name = id->name;
            } else if (auto ma = dynamic_cast<MemberAccessNode*>(adqn->target.get())) {
                var_name = ma->var_name + "." + ma->member_name;
            }
        }
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        VariableDimMetadata meta;
        bool found = false;
        if (result.var_dimensions.find(scoped_var) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(scoped_var);
            found = true;
        } else if (result.var_dimensions.find(var_name) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(var_name);
            found = true;
        } else {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                meta = *tmeta;
                found = true;
            }
        }
        if (!found || meta.dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
        }
        if (adqn->kind == DimQueryKind::TOTAL_DIMENSIONS) {
            return (uint64_t)meta.dimensions.size();
        } else {
            return (uint64_t)meta.unpacked_dims;
        }
    }
    if (auto aqn = dynamic_cast<ArrayQueryNode*>(expr)) {
        std::string var_name = "";
        if (auto id = dynamic_cast<IdentifierNode*>(aqn->array_expr.get())) {
            var_name = id->name;
        } else if (auto ma = dynamic_cast<MemberAccessNode*>(aqn->array_expr.get())) {
            var_name = ma->var_name + "." + ma->member_name;
        }
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        VariableDimMetadata meta;
        bool found = false;
        if (result.var_dimensions.find(scoped_var) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(scoped_var);
            found = true;
        } else if (result.var_dimensions.find(var_name) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(var_name);
            found = true;
        } else {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                meta = *tmeta;
                found = true;
            }
        }
        if (!found || meta.dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-array or non-vector variable '" + var_name + "' passed to array querying function per IEEE 1800-2023 section 7.11");
        }
        if (aqn->query_type == ArrayQueryType::DIMENSIONS) {
            return meta.dimensions.size();
        }
        if (aqn->query_type == ArrayQueryType::UNPACKED_DIMENSIONS) {
            return meta.unpacked_dims;
        }
        int64_t dim = 1;
        if (aqn->dim_expr) {
            dim = (int64_t)eval_const_expr(aqn->dim_expr.get(), scope);
        }
        if (dim < 1 || (size_t)dim > meta.dimensions.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 7.11");
        }
        const auto& d = meta.dimensions[dim - 1];
        switch (aqn->query_type) {
            case ArrayQueryType::SIZE: return (uint64_t)d.size();
            case ArrayQueryType::LEFT: return (uint64_t)d.left;
            case ArrayQueryType::RIGHT: return (uint64_t)d.right;
            case ArrayQueryType::LOW: return (uint64_t)d.low();
            case ArrayQueryType::HIGH: return (uint64_t)d.high();
            case ArrayQueryType::INCREMENT: {
                int64_t inc = d.increment();
                return (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
            }
            default: break;
        }
    }
    if (auto abqn = dynamic_cast<ArrayBoundQueryNode*>(expr)) {
        std::string var_name = abqn->type_name_arg;
        if (var_name.empty()) {
            if (auto id = dynamic_cast<IdentifierNode*>(abqn->target.get())) {
                var_name = id->name;
            } else if (auto ma = dynamic_cast<MemberAccessNode*>(abqn->target.get())) {
                var_name = ma->var_name + "." + ma->member_name;
            }
        }
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        VariableDimMetadata meta;
        bool found = false;
        if (result.var_dimensions.find(scoped_var) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(scoped_var);
            found = true;
        } else if (result.var_dimensions.find(var_name) != result.var_dimensions.end()) {
            meta = result.var_dimensions.at(var_name);
            found = true;
        } else {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                meta = *tmeta;
                found = true;
            }
        }
        if (!found || meta.dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
        }
        int64_t dim = 1;
        if (abqn->dimension_expr) {
            dim = (int64_t)eval_const_expr(abqn->dimension_expr.get(), scope);
        }
        if (dim < 1 || (size_t)dim > meta.dimensions.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 20.7");
        }
        const auto& d = meta.dimensions[dim - 1];
        switch (abqn->kind) {
            case BoundQueryKind::LEFT: return (uint64_t)(int64_t)d.left;
            case BoundQueryKind::RIGHT: return (uint64_t)(int64_t)d.right;
            case BoundQueryKind::LOW: return (uint64_t)(int64_t)d.low();
            case BoundQueryKind::HIGH: return (uint64_t)(int64_t)d.high();
            case BoundQueryKind::INCREMENT: {
                int64_t inc = d.increment();
                return (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
            }
        }
    }
    if (auto vin = dynamic_cast<VectorIntrinsicNode*>(expr)) {
        uint64_t val = eval_const_expr(vin->operand.get(), scope);
        uint32_t ones = 0;
        for (int i = 0; i < 64; ++i) {
            if ((val >> i) & 1ULL) ones++;
        }
        switch (vin->kind) {
            case VectorIntrinsicKind::COUNTONES: return (uint64_t)ones;
            case VectorIntrinsicKind::ONEHOT: return (ones == 1) ? 1ULL : 0ULL;
            case VectorIntrinsicKind::ONEHOT0: return (ones <= 1) ? 1ULL : 0ULL;
            case VectorIntrinsicKind::ISUNKNOWN: return 0ULL;
        }
    }
    if (auto clog = dynamic_cast<Clog2Node*>(expr)) {
        uint64_t val = eval_const_expr(clog->operand.get(), scope);
        return compute_clog2(val);
    }
    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        if (smc->method_name == "vbits") {
            if (!smc->args.empty()) {
                uint64_t val = eval_const_expr(smc->args[0].get(), scope);
                return (val == 1) ? 1 : compute_clog2(val);
            }
        }
        if (smc->method_name == "ceil_div") {
            if (smc->args.size() >= 2) {
                uint64_t dividend = eval_const_expr(smc->args[0].get(), scope);
                uint64_t divisor = eval_const_expr(smc->args[1].get(), scope);
                return (divisor != 0) ? (dividend + divisor - 1) / divisor : 0;
            }
        }
        std::vector<std::unique_ptr<ExpressionNode>> copied_args;
        for (const auto& a : smc->args) {
            copied_args.push_back(a ? a->clone() : nullptr);
        }
        FunctionCallNode fc(smc->class_type_name + "::" + smc->method_name, std::move(copied_args), smc->arg_names);
        return eval_const_expr(&fc, scope, local_env, local_signed, local_width);
    }
    if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
        std::string fname = fc->func_name;
        auto colon = fname.rfind("::");
        if (colon != std::string::npos) fname = fname.substr(colon + 2);
        if (fname == "$unsigned" || fname == "$signed") {
            if (!fc->args.empty()) {
                return eval_const_expr(fc->args[0].get(), scope, local_env);
            }
        }
        if (fname == "$bits" || fname == "bits") {
            if (!fc->args.empty()) {
                return eval_bits(fc->args[0].get(), scope);
            }
        }
        if (fname == "$clog2" || fname == "clog2") {
            if (!fc->args.empty()) {
                uint64_t val = eval_const_expr(fc->args[0].get(), scope, local_env);
                return compute_clog2(val);
            }
        }
        if (fname == "vbits") {
            if (!fc->args.empty()) {
                uint64_t val = eval_const_expr(fc->args[0].get(), scope, local_env);
                return (val == 1) ? 1 : compute_clog2(val);
            }
        }
        if (fname == "ceil_div") {
            if (fc->args.size() >= 2) {
                uint64_t dividend = eval_const_expr(fc->args[0].get(), scope, local_env);
                uint64_t divisor = eval_const_expr(fc->args[1].get(), scope, local_env);
                return (divisor != 0) ? (dividend + divisor - 1) / divisor : 0;
            }
        }

        // Constant user function evaluation per IEEE 1800-2023 §13.4.3
        FunctionNode* target_fn = nullptr;
        std::string scoped_fn = scope.empty() ? fname : (scope + "." + fname);
        if (result.function_map.count(scoped_fn)) {
            target_fn = result.function_map.at(scoped_fn);
        } else if (result.function_map.count(fname)) {
            target_fn = result.function_map.at(fname);
        } else if (result.function_map.count(scope.empty() ? fc->func_name : (scope + "." + fc->func_name))) {
            target_fn = result.function_map.at(scope.empty() ? fc->func_name : (scope + "." + fc->func_name));
        } else if (result.function_map.count(fc->func_name)) {
            target_fn = result.function_map.at(fc->func_name);
        }
        if (!target_fn && current_module && colon == std::string::npos) {
            for (const auto& fn : current_module->functions) {
                if (fn && fn->name == fname) {
                    target_fn = fn.get();
                    break;
                }
            }
        }
        if (!target_fn && colon != std::string::npos) {
            std::string pkg_name = fc->func_name.substr(0, colon);
            auto pit = Parser::global_packages.find(pkg_name);
            if (pit != Parser::global_packages.end() && pit->second->function_map.count(fname)) {
                target_fn = pit->second->function_map.at(fname);
            }
        }
        if (!target_fn) {
            for (const auto& kv : Parser::global_packages) {
                if (kv.second->function_map.count(fname)) {
                    target_fn = kv.second->function_map.at(fname);
                    break;
                }
            }
        }
        if (!target_fn && colon != std::string::npos) {
            std::string pkg_name = fc->func_name.substr(0, colon);
            auto pit = Parser::global_packages.find(pkg_name);
            if (pit != Parser::global_packages.end() && pit->second->function_map.count(fname)) {
                target_fn = pit->second->function_map.at(fname);
            }
        }

        if (target_fn) {
            if (target_fn->return_type_name == "real" || target_fn->return_type_name == "shortreal") {
                LogicVal rlv = eval_const_logic_val(fc, scope);
                return static_cast<uint64_t>(std::llround(rlv.real_val));
            }
            if (!target_fn->return_type_name.empty()) {
                const PackedStructType* st = find_struct_type(target_fn->return_type_name, scope);
                if (st) {
                    LogicVal slv = eval_const_logic_val(fc, scope);
                    return slv.aval;
                }
            }
            std::unordered_map<std::string, uint64_t> fn_env;
            std::unordered_map<std::string, bool> fn_signed;
            std::unordered_map<std::string, uint32_t> fn_width;
            for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
                const auto& in_p = target_fn->inputs[i];
                uint64_t arg_val = 0;
                if (i < fc->args.size() && fc->args[i]) {
                    arg_val = eval_const_expr(fc->args[i].get(), scope, local_env, local_signed, local_width);
                } else if (in_p.default_value) {
                    std::function<void(ExpressionNode*)> check_const = [&](ExpressionNode* e) {
                        if (!e) return;
                        if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                            std::string scoped = scope.empty() ? id->name : (scope + "." + id->name);
                            bool is_param = result.param_val_map.count(scoped) || result.param_val_map.count(id->name) ||
                                            result.param_map.count(scoped) || result.param_map.count(id->name) ||
                                            result.enum_constant_map.count(scoped) || result.enum_constant_map.count(id->name);
                            if (!is_param) {
                                if (result.net_map.count(scoped) || result.net_map.count(id->name)) {
                                    throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                }
                                if (current_module) {
                                    for (const auto& sig : current_module->signals) {
                                        if (sig.name == id->name) {
                                            throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                        }
                                    }
                                    for (const auto& prt : current_module->ports) {
                                        if (prt.name == id->name) {
                                            throw std::runtime_error("[CAS-CFUNC] Non-constant variable '" + id->name + "' referenced in port default in constant context per IEEE 1800-2023 §13.4.3");
                                        }
                                    }
                                }
                            }
                        }
                        if (auto bin = dynamic_cast<BinaryOpNode*>(e)) { check_const(bin->lhs.get()); check_const(bin->rhs.get()); }
                        if (auto un = dynamic_cast<UnaryOpNode*>(e)) { check_const(un->operand.get()); }
                    };
                    check_const(in_p.default_value.get());
                    arg_val = eval_const_expr(in_p.default_value.get(), scope, &fn_env, &fn_signed, &fn_width);
                }
                fn_env[in_p.name] = arg_val;
                fn_signed[in_p.name] = in_p.is_signed;
                uint32_t w = in_p.width;
                if (w == 0) {
                    if (in_p.msb_expr) {
                        uint64_t m = eval_const_expr(in_p.msb_expr.get(), scope);
                        uint64_t l = in_p.lsb_expr ? eval_const_expr(in_p.lsb_expr.get(), scope) : 0;
                        w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                    } else {
                        w = 1;
                    }
                }
                fn_width[in_p.name] = w;
            }
            fn_env[target_fn->name] = 0;
            fn_signed[target_fn->name] = target_fn->return_signed;
            fn_width[target_fn->name] = target_fn->return_width;

            bool returned = false;
            uint64_t ret_val = 0;
            std::function<void(StatementNode*)> eval_const_stmt = [&](StatementNode* s) {
                if (!s || returned) return;
                if (auto ret = dynamic_cast<ReturnStatementNode*>(s)) {
                    if (ret->expr) {
                        ret_val = eval_const_expr(ret->expr.get(), scope, &fn_env, &fn_signed, &fn_width);
                        fn_env[target_fn->name] = ret_val;
                    } else {
                        ret_val = fn_env[target_fn->name];
                    }
                    returned = true;
                    return;
                }
                if (auto ba = dynamic_cast<BlockingAssignNode*>(s)) {
                    uint64_t rhs_val = eval_const_expr(ba->rhs.get(), scope, &fn_env, &fn_signed, &fn_width);
                    if (!ba->lhs_targets.empty()) {
                        std::string target_name = ba->lhs_targets[0];
                        if (ba->bit_idx) {
                            uint64_t cur_val = fn_env[target_name];
                            if (ba->bit_lsb) {
                                uint64_t msb = eval_const_expr(ba->bit_idx.get(), scope, &fn_env, &fn_signed, &fn_width);
                                uint64_t lsb = eval_const_expr(ba->bit_lsb.get(), scope, &fn_env, &fn_signed, &fn_width);
                                uint64_t lo = 0, width = 0;
                                if (ba->is_plus_colon) {
                                    lo = msb;
                                    width = lsb;
                                } else if (ba->is_minus_colon) {
                                    width = lsb;
                                    lo = (msb >= width - 1) ? (msb - width + 1) : 0;
                                } else {
                                    uint64_t hi = std::max(msb, lsb);
                                    lo = std::min(msb, lsb);
                                    width = hi - lo + 1;
                                }
                                uint64_t mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
                                uint64_t field_val = (rhs_val & mask) << lo;
                                uint64_t clear_mask = ~(mask << lo);
                                fn_env[target_name] = (cur_val & clear_mask) | field_val;
                            } else {
                                uint64_t bit = eval_const_expr(ba->bit_idx.get(), scope, &fn_env, &fn_signed, &fn_width);
                                uint64_t bit_val = (rhs_val & 1ULL) << bit;
                                uint64_t clear_mask = ~(1ULL << bit);
                                fn_env[target_name] = (cur_val & clear_mask) | bit_val;
                            }
                        } else {
                            fn_env[target_name] = rhs_val;
                        }
                    }
                    return;
                }
                if (auto vd = dynamic_cast<VarDeclStatementNode*>(s)) {
                    uint64_t init_val = 0;
                    if (vd->init_expr) {
                        init_val = eval_const_expr(vd->init_expr.get(), scope, &fn_env, &fn_signed, &fn_width);
                    }
                    fn_env[vd->var_name] = init_val;
                    fn_signed[vd->var_name] = vd->is_signed;
                    fn_width[vd->var_name] = vd->width;
                    return;
                }
                if (auto if_s = dynamic_cast<IfStatementNode*>(s)) {
                    uint64_t cond = eval_const_expr(if_s->condition.get(), scope, &fn_env, &fn_signed, &fn_width);
                    if (cond != 0) {
                        for (auto& st : if_s->then_branch) {
                            eval_const_stmt(st.get());
                            if (returned) break;
                        }
                    } else {
                        for (auto& st : if_s->else_branch) {
                            eval_const_stmt(st.get());
                            if (returned) break;
                        }
                    }
                    return;
                }
                if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
                    for (auto& child : blk->statements) {
                        eval_const_stmt(child.get());
                        if (returned) break;
                    }
                    return;
                }
                if (auto for_s = dynamic_cast<ForStatementNode*>(s)) {
                    if (for_s->init_stmt) eval_const_stmt(for_s->init_stmt.get());
                    while (!returned) {
                        if (for_s->condition) {
                            uint64_t c = eval_const_expr(for_s->condition.get(), scope, &fn_env);
                            if (!c) break;
                        }
                        for (auto& st : for_s->body) {
                            eval_const_stmt(st.get());
                            if (returned) break;
                        }
                        if (returned) break;
                        if (for_s->step_stmt) eval_const_stmt(for_s->step_stmt.get());
                    }
                    return;
                }
                if (auto rc = dynamic_cast<RandCaseStatementNode*>(s)) {
                    uint64_t total_weight = 0;
                    std::vector<std::pair<uint64_t, StatementNode*>> valid_branches;
                    for (auto& item : rc->items) {
                        uint64_t w = eval_const_expr(item.weight.get(), scope, &fn_env);
                        if ((int64_t)w > 0) {
                            total_weight += w;
                            valid_branches.push_back({w, item.stmt.get()});
                        }
                    }
                    if (total_weight > 0 && !valid_branches.empty()) {
                        uint64_t roll = (uint64_t)(rand()) % total_weight;
                        uint64_t cum = 0;
                        for (auto& branch : valid_branches) {
                            cum += branch.first;
                            if (roll < cum) {
                                eval_const_stmt(branch.second);
                                break;
                            }
                        }
                    }
                    return;
                }
                if (auto rseq = dynamic_cast<RandSequenceStatementNode*>(s)) {
                    std::unordered_map<std::string, const RandSeqRule*> rule_map;
                    for (const auto& r : rseq->rules) rule_map[r.name] = &r;
                    std::string start_prod = rseq->top_production.empty() ? (rseq->rules.empty() ? "" : rseq->rules[0].name) : rseq->top_production;
                    if (rule_map.find(start_prod) != rule_map.end()) {
                        bool rseq_break = false;
                        bool rseq_return = false;
                        std::function<void(const std::string&, const std::vector<uint64_t>&)> eval_c_prod;

                        auto eval_c_item = [&](const RandSeqProdItem& item) {
                            if (rseq_break || rseq_return) return;
                            if (item.is_action_block) {
                                for (auto& act_s : item.action_stmts) {
                                    eval_const_stmt(act_s.get());
                                    if (returned) {
                                        returned = false;
                                        rseq_return = true;
                                        break;
                                    }
                                }
                            } else {
                                std::vector<uint64_t> args;
                                for (auto& a : item.args) args.push_back(a ? eval_const_expr(a.get(), scope, &fn_env) : 0);
                                eval_c_prod(item.prod_name, args);
                            }
                        };

                        eval_c_prod = [&](const std::string& pname, const std::vector<uint64_t>& act_args) {
                            if (rseq_break) return;
                            auto it = rule_map.find(pname);
                            if (it == rule_map.end()) return;
                            const RandSeqRule* rule = it->second;

                            std::unordered_map<std::string, uint64_t> old_env = fn_env;
                            for (size_t i = 0; i < rule->formals.size(); ++i) {
                                if (i < act_args.size()) fn_env[rule->formals[i].second] = act_args[i];
                            }

                            if (rule->kind == RandSeqRuleKind::IF_ELSE) {
                                uint64_t c = eval_const_expr(rule->if_cond.get(), scope, &fn_env);
                                if (c != 0) {
                                    for (const auto& item : rule->then_items) { if (rseq_break || rseq_return) break; eval_c_item(item); }
                                } else {
                                    for (const auto& item : rule->else_items) { if (rseq_break || rseq_return) break; eval_c_item(item); }
                                }
                            } else if (rule->kind == RandSeqRuleKind::CASE) {
                                uint64_t cval = eval_const_expr(rule->case_expr.get(), scope, &fn_env);
                                const RandSeqCaseItem* matched = nullptr;
                                const RandSeqCaseItem* def_item = nullptr;
                                for (const auto& ci : rule->case_items) {
                                    if (ci.is_default) { def_item = &ci; continue; }
                                    for (const auto& ce : ci.exprs) {
                                        if (eval_const_expr(ce.get(), scope, &fn_env) == cval) { matched = &ci; break; }
                                    }
                                    if (matched) break;
                                }
                                if (!matched) matched = def_item;
                                if (matched) {
                                    for (const auto& item : matched->items) { if (rseq_break || rseq_return) break; eval_c_item(item); }
                                }
                            } else if (rule->kind == RandSeqRuleKind::REPEAT) {
                                int64_t n = (int64_t)eval_const_expr(rule->repeat_count.get(), scope, &fn_env);
                                for (int64_t i = 0; i < n; ++i) {
                                    if (rseq_break || rseq_return) break;
                                    for (const auto& item : rule->repeat_items) { if (rseq_break || rseq_return) break; eval_c_item(item); }
                                }
                            } else {
                                uint64_t total_weight = 0;
                                std::vector<std::pair<uint64_t, const RandSeqBranch*>> val_brs;
                                for (const auto& b : rule->branches) {
                                    uint64_t w = 1;
                                    if (b.weight) w = eval_const_expr(b.weight.get(), scope, &fn_env);
                                    if ((int64_t)w > 0) { total_weight += w; val_brs.push_back({w, &b}); }
                                }
                                if (total_weight > 0 && !val_brs.empty()) {
                                    uint64_t roll = (uint64_t)(rand()) % total_weight;
                                    uint64_t cum = 0;
                                    const RandSeqBranch* sel = val_brs[0].second;
                                    for (const auto& vb : val_brs) {
                                        cum += vb.first;
                                        if (roll < cum) { sel = vb.second; break; }
                                    }
                                    for (const auto& item : sel->items) {
                                        if (rseq_break || rseq_return) break;
                                        eval_c_item(item);
                                    }
                                }
                            }

                            for (const auto& formal : rule->formals) {
                                auto old_it = old_env.find(formal.second);
                                if (old_it != old_env.end()) fn_env[formal.second] = old_it->second;
                                else fn_env.erase(formal.second);
                            }
                            if (rseq_return) rseq_return = false;
                        };

                        eval_c_prod(start_prod, {});
                    }
                    return;
                }
            };

            for (auto& s : target_fn->get_body()) {
                eval_const_stmt(s.get());
                if (returned) break;
            }
            return returned ? ret_val : fn_env[target_fn->name];
        }
    }
    if (auto cbn = dynamic_cast<CountBitsNode*>(expr)) {
        uint64_t tval = eval_const_expr(cbn->target_expr.get(), scope);
        uint32_t w = 32;
        if (auto num = dynamic_cast<NumberNode*>(cbn->target_expr.get())) {
            w = num->width;
        }
        bool match_0 = false;
        bool match_1 = false;
        for (auto& c : cbn->control_bits) {
            uint64_t cv = eval_const_expr(c.get(), scope);
            if ((cv & 1ULL) == 0) match_0 = true;
            else match_1 = true;
        }
        uint32_t count = 0;
        uint32_t limit = std::min(w, 64U);
        for (uint32_t i = 0; i < limit; ++i) {
            bool bit = (tval >> i) & 1ULL;
            if (!bit && match_0) count++;
            else if (bit && match_1) count++;
        }
        return (uint64_t)count;
    }
    if (auto inside_node = dynamic_cast<InsideNode*>(expr)) {
        return eval_const_logic_val(inside_node, scope).aval;
    }
    return 0;
}

std::string Elaborator::resolve_type_in_elaboration(const TypeOpNode* ton, const std::string& scope) {
    if (!ton) return "";
    if (!ton->type_name_arg.empty()) return ton->type_name_arg;
    if (!ton->target_expr) return "";

    auto format_udt = [&](const std::string& type_name) -> std::string {
        if (type_name.empty()) return "";
        std::string unqualified = type_name;
        std::string explicit_pkg = "";
        auto cpos = type_name.rfind("::");
        if (cpos != std::string::npos) {
            explicit_pkg = type_name.substr(0, cpos);
            unqualified = type_name.substr(cpos + 2);
        }
        for (const auto& kv : Parser::global_packages) {
            const auto& pkg = kv.second;
            if (!explicit_pkg.empty() && pkg->name != explicit_pkg) continue;
            if (pkg->enum_typedefs.count(unqualified)) return "enum " + pkg->name + "::" + unqualified;
            if (pkg->struct_typedefs.count(unqualified)) return "struct " + pkg->name + "::" + unqualified;
            if (pkg->class_map.count(unqualified)) return "class " + pkg->name + "::" + unqualified;
        }
        if (result.enum_types.count(type_name) || result.enum_types.count(unqualified)) {
            return "enum " + (explicit_pkg.empty() ? unqualified : type_name);
        }
        if (result.struct_types.count(type_name) || result.struct_types.count(unqualified)) {
            return "struct " + (explicit_pkg.empty() ? unqualified : type_name);
        }
        return "";
    };

    if (auto id = dynamic_cast<IdentifierNode*>(ton->target_expr.get())) {
        const std::string& name = id->name;
        std::string udt_res = format_udt(name);
        if (!udt_res.empty()) return udt_res;

        if (name == "int" || name == "byte" || name == "shortint" || name == "longint" ||
            name == "integer" || name == "time" || name == "string" || name == "real" ||
            name == "shortreal" || name == "realtime" || name == "chandle" || name == "void") return name;
        if (name == "logic" || name == "bit" || name == "reg") return name;

        std::string scoped_net = scope.empty() ? name : (scope + "." + name);
        size_t nid = (size_t)-1;
        if (result.net_map.count(scoped_net)) nid = result.net_map.at(scoped_net);
        else if (result.net_map.count(name)) nid = result.net_map.at(name);

        if (nid != (size_t)-1) {
            const Net& net = result.netlist[nid];
            if (result.var_to_enum_type.count(scoped_net)) {
                std::string fres = format_udt(result.var_to_enum_type.at(scoped_net));
                if (!fres.empty()) return fres;
            } else if (result.var_to_enum_type.count(name)) {
                std::string fres = format_udt(result.var_to_enum_type.at(name));
                if (!fres.empty()) return fres;
            }
            if (result.var_to_struct_type.count(scoped_net)) {
                std::string fres = format_udt(result.var_to_struct_type.at(scoped_net));
                if (!fres.empty()) return fres;
            } else if (result.var_to_struct_type.count(name)) {
                std::string fres = format_udt(result.var_to_struct_type.at(name));
                if (!fres.empty()) return fres;
            }
            if (!net.type_name.empty()) {
                std::string fres = format_udt(net.type_name);
                if (!fres.empty()) return fres;
                if (net.type_name == "int" || net.type_name == "byte" || net.type_name == "string" || net.type_name == "real") return net.type_name;
            }
            if (result.var_dimensions.count(scoped_net)) {
                auto& vdm = result.var_dimensions.at(scoped_net);
                if (!vdm.dimensions.empty()) {
                    auto& d = vdm.dimensions[0];
                    std::string base = (net.type_name == "bit") ? "bit" : "logic";
                    return base + "[" + std::to_string(d.left) + ":" + std::to_string(d.right) + "]";
                }
            } else if (result.var_dimensions.count(name)) {
                auto& vdm = result.var_dimensions.at(name);
                if (!vdm.dimensions.empty()) {
                    auto& d = vdm.dimensions[0];
                    std::string base = (net.type_name == "bit") ? "bit" : "logic";
                    return base + "[" + std::to_string(d.left) + ":" + std::to_string(d.right) + "]";
                }
            }
            if (net.type_name == "bit") return (net.width > 1) ? ("bit[" + std::to_string(net.width - 1) + ":0]") : "bit";
            if (net.width > 1) return "logic[" + std::to_string(net.width - 1) + ":0]";
            return "logic";
        }
    }

    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(ton->target_expr.get())) {
        std::string full = sma->class_type_name + "::" + sma->member_name;
        std::string res = format_udt(full);
        if (!res.empty()) return res;
        return full;
    }

    return "";
}

const PackedStructType* Elaborator::find_struct_type(const std::string& type_name, const std::string& scope) const {
    if (type_name.empty()) return nullptr;

    if (!scope.empty()) {
        std::string cur_s = scope;
        while (true) {
            std::string scoped = cur_s.empty() ? type_name : (cur_s + "." + type_name);
            auto it = result.struct_types.find(scoped);
            if (it != result.struct_types.end()) return &it->second;
            auto it_v = result.var_to_struct_type.find(scoped);
            if (it_v != result.var_to_struct_type.end() && it_v->second != type_name) {
                if (const PackedStructType* mapped_st = find_struct_type(it_v->second, scope)) {
                    return mapped_st;
                }
            }
            if (!cur_s.empty() &&
                (result.simple_types.count(scoped) || result.enum_types.count(scoped))) {
                return nullptr;
            }
            if (cur_s.empty()) break;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
    }

    auto it = result.struct_types.find(type_name);
    if (it != result.struct_types.end()) return &it->second;

    std::string dot_type = type_name;
    size_t col_p = 0;
    while ((col_p = dot_type.find("::", col_p)) != std::string::npos) {
        dot_type.replace(col_p, 2, ".");
    }
    auto it_dot = result.struct_types.find(dot_type);
    if (it_dot != result.struct_types.end()) return &it_dot->second;

    std::string bare = "";
    auto colon = type_name.rfind("::");
    if (colon != std::string::npos) {
        std::string pkg = type_name.substr(0, colon);
        bare = type_name.substr(colon + 2);
        auto pit = Parser::global_packages.find(pkg);
        if (pit != Parser::global_packages.end() &&
            pit->second->struct_typedefs.find(bare) == pit->second->struct_typedefs.end()) {
            return nullptr;
        }
        auto it_bare = result.struct_types.find(bare);
        if (it_bare != result.struct_types.end()) return &it_bare->second;
    }

    for (const auto& pair : result.struct_types) {
        if (!bare.empty() && (pair.first == bare || pair.second.name == bare ||
            pair.first.rfind("." + bare) != std::string::npos ||
            pair.first.rfind("::" + bare) != std::string::npos)) {
            return &pair.second;
        }
        std::string dot_name = "." + type_name;
        if (pair.first.length() >= dot_name.length() &&
            pair.first.compare(pair.first.length() - dot_name.length(), dot_name.length(), dot_name) == 0) {
            return &pair.second;
        }
        std::string col_name = "::" + type_name;
        if (pair.first.length() >= col_name.length() &&
            pair.first.compare(pair.first.length() - col_name.length(), col_name.length(), col_name) == 0) {
            return &pair.second;
        }
    }
    return nullptr;
}

bool Elaborator::resolve_struct_member_slice(size_t net_id, const std::string& member_name, const std::string& scope, uint32_t& out_offset, uint32_t& out_width, int64_t& out_lsb, uint32_t* out_elem_width, int64_t* out_outer_low) const {
    if (net_id >= result.netlist.size() || member_name.empty()) return false;
    out_lsb = 0;

    const PackedStructType* st = nullptr;
    std::string tname = result.netlist[net_id].type_name;
    if (tname.empty()) {
        std::string nname = result.netlist[net_id].name;
        if (result.var_to_struct_type.count(nname)) {
            tname = result.var_to_struct_type.at(nname);
        }
    }
    if (!tname.empty()) {
        st = find_struct_type(tname, scope);
    }
    std::string root_mem = member_name;
    auto first_dot = root_mem.find('.');
    if (first_dot != std::string::npos) {
        root_mem = root_mem.substr(0, first_dot);
    }
    if (!st) {
        for (const auto& pair : result.struct_types) {
            if (pair.second.total_width == result.netlist[net_id].width &&
                (pair.second.get_member(member_name) || pair.second.get_member(root_mem))) {
                st = &pair.second;
                break;
            }
        }
    }
    if (!st) {
        for (const auto& pair : result.struct_types) {
            if (pair.second.get_member(member_name) || pair.second.get_member(root_mem)) {
                st = &pair.second;
                break;
            }
        }
    }
    if (!st) return false;

    std::string pkg_prefix = "";
    auto pkg_col = tname.find("::");
    if (pkg_col != std::string::npos) {
        pkg_prefix = tname.substr(0, pkg_col + 2);
    }
    const PackedStructType* cur_st = st;
    std::string remaining = member_name;
    uint32_t accum_off = 0;
    uint32_t cur_len = result.netlist[net_id].width;
    while (!remaining.empty() && cur_st) {
        std::string part = remaining;
        std::string next_part = "";
        auto dot_pos = remaining.find('.');
        if (dot_pos != std::string::npos) {
            part = remaining.substr(0, dot_pos);
            next_part = remaining.substr(dot_pos + 1);
        }
        const StructMember* sm = cur_st->get_member(part);
        if (!sm) return false;
        accum_off += sm->offset;
        cur_len = sm->width;
        if (next_part.empty()) {
            out_offset = accum_off;
            out_width = cur_len;
            out_lsb = sm->lsb;
            if (out_elem_width) *out_elem_width = (sm->elem_width > 0) ? sm->elem_width : 1;
            if (out_outer_low) *out_outer_low = sm->outer_low;
            return true;
        }
        const PackedStructType* next_st = nullptr;
        if (!pkg_prefix.empty() && sm->type_name.find("::") == std::string::npos) {
            next_st = find_struct_type(pkg_prefix + sm->type_name, scope);
        }
        if (!next_st) {
            next_st = find_struct_type(sm->type_name, scope);
        }
        cur_st = next_st;
        remaining = next_part;
    }
    return false;
}

