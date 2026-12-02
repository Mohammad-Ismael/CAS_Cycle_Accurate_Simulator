#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::eval_member_or_access(ExpressionNode* expr, const std::string& scope, bool& handled) {
    handled = true;
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        std::string full_id = sma->class_type_name + "::" + sma->member_name;
        if (engine.param_val_map.find(full_id) != engine.param_val_map.end()) {
            return engine.param_val_map.at(full_id);
        }
        if (engine.param_map.find(full_id) != engine.param_map.end()) {
            return LogicVal::make_known(32, engine.param_map.at(full_id));
        }
        if (engine.enum_constant_map.find(full_id) != engine.enum_constant_map.end()) {
            return engine.enum_constant_map.at(full_id);
        }
        if (engine.net_map.find(full_id) != engine.net_map.end()) {
            return engine.netlist[engine.net_map.at(full_id)].value;
        }
        if (engine.package_defs.find(sma->class_type_name) != engine.package_defs.end()) {
            const auto& pkg = engine.package_defs.at(sma->class_type_name);
            for (const auto& p : pkg->parameters) {
                if (p.name == sma->member_name) {
                    return eval(p.default_expr.get(), sma->class_type_name);
                }
            }
            if (pkg->param_constants.count(sma->member_name)) {
                return LogicVal::make_known(32, pkg->param_constants.at(sma->member_name));
            }
            if (pkg->enum_constant_map.count(sma->member_name)) {
                return pkg->enum_constant_map.at(sma->member_name);
            }
        }
        return engine.get_class_static_var(sma->class_type_name, sma->member_name);
    }

    if (auto member_node = dynamic_cast<MemberAccessNode*>(expr)) {
        if (member_node->var_name.empty() && member_node->index_expr) {
            LogicVal base_val = eval(member_node->index_expr.get(), scope);
            if (!base_val.is_unpacked && base_val.aval != 0) {
                auto cl_obj = engine.get_class_object(base_val.aval);
                if (cl_obj) {
                    if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_node->member_name)) {
                        return engine.get_class_static_var(cl_obj->class_type_name, member_node->member_name);
                    }
                    return cl_obj->get_property(member_node->member_name);
                }
            }
            const PackedStructType* st = find_struct_type_by_member("", member_node->member_name, base_val.width, scope);
            if (st) {
                const StructMember* sm = st->get_member(member_node->member_name);
                if (sm) {
                    uint32_t m_offset = sm->offset;
                    uint32_t m_width = sm->width;
                    if (member_node->has_member_select) {
                        if (member_node->is_part_select) {
                            uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                            uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                            uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                            uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                            m_offset += eff_lsb;
                            m_width = w;
                        } else {
                            uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                            if (sm && sm->elem_width > 1) {
                                int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                if (rel >= 0) {
                                    m_offset += (uint32_t)(rel * sm->elem_width);
                                    m_width = sm->elem_width;
                                }
                            } else {
                                m_offset += (uint32_t)b_idx;
                                m_width = 1;
                            }
                        }
                    }
                    return base_val.extract_slice(m_offset, m_width);
                }
            }
            return base_val;
        }

        if (member_node->index_expr) {
            LogicVal idx_v = eval(member_node->index_expr.get(), scope);
            if (!idx_v.is_unknown()) {
                int64_t addr = (int64_t)idx_v.aval;
                LocalVar* local_arr = nullptr;
                if (context.has_active_frame()) local_arr = context.lookup_local(member_node->var_name);
                if (!local_arr && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        local_arr = it->local_frame.get_var(member_node->var_name);
                        if (local_arr) break;
                    }
                }
                if (local_arr) {
                    uint64_t handle_id = 0;
                    if (local_arr->is_unpacked_array) {
                        int64_t rel_idx = addr - local_arr->arr_start_idx;
                        if (rel_idx >= 0 && (size_t)rel_idx < local_arr->unpacked_elements.size()) {
                            handle_id = local_arr->unpacked_elements[rel_idx].aval;
                        }
                    } else if (local_arr->is_dynamic_array) {
                        if (addr >= 0 && (size_t)addr < local_arr->dyn_array_data.elements.size()) {
                            handle_id = local_arr->dyn_array_data.elements[addr].aval;
                        }
                    } else if (local_arr->is_queue) {
                        if (addr >= 0 && (size_t)addr < local_arr->queue_data.elements.size()) {
                            handle_id = local_arr->queue_data.elements[addr].aval;
                        }
                    }
                    if (handle_id == 0) {
                        std::string elem_vname = member_node->var_name + "[" + std::to_string(addr) + "]";
                        LocalVar* elem_lv = context.has_active_frame() ? context.lookup_local(elem_vname) : nullptr;
                        if (!elem_lv && current_bp && !current_bp->call_stack.empty()) {
                            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                elem_lv = it->local_frame.get_var(elem_vname);
                                if (elem_lv) break;
                            }
                        }
                        if (elem_lv && elem_lv->is_class_handle) {
                            handle_id = elem_lv->value.aval;
                        }
                    }
                    if (handle_id != 0) {
                        auto cl_obj = engine.get_class_object(handle_id);
                        if (cl_obj) {
                            if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_node->member_name)) {
                                return engine.get_class_static_var(cl_obj->class_type_name, member_node->member_name);
                            }
                            return cl_obj->get_property(member_node->member_name);
                        }
                    }
                }
                std::string scoped_mem = scope.empty() ? member_node->var_name : (scope + "." + member_node->var_name);
                auto it = engine.memory_map.find(scoped_mem);
                if (it == engine.memory_map.end()) {
                    std::string cur_s = scope;
                    while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + member_node->var_name) == engine.memory_map.end()) {
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (!cur_s.empty()) it = engine.memory_map.find(cur_s + "." + member_node->var_name);
                    else if (engine.memory_map.find(member_node->var_name) != engine.memory_map.end()) {
                        it = engine.memory_map.find(member_node->var_name);
                    }
                }
                if (it != engine.memory_map.end()) {
                    LogicVal cur_word = it->second.get_word(addr);
                    std::string type_name = "";
                    if (engine.var_to_struct_type.find(it->first) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(it->first);
                    } else if (engine.var_to_struct_type.find(member_node->var_name) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(member_node->var_name);
                    }
                    std::string first_part = member_node->member_name;
                    auto dp = first_part.find('.');
                    if (dp != std::string::npos) first_part = first_part.substr(0, dp);
                    const PackedStructType* st = find_struct_type_by_member(type_name, first_part, cur_word.width, scope);
                    if (!st && !type_name.empty()) st = find_struct_type(type_name, scope);
                    if (st) {
                        const PackedStructType* cur_st = st;
                        std::string remaining = member_node->member_name;
                        uint32_t m_offset = 0;
                        uint32_t m_width = cur_word.width;
                        bool resolved = false;
                        const StructMember* sm = nullptr;
                        while (!remaining.empty() && cur_st) {
                            std::string part = remaining;
                            std::string next_part = "";
                            auto d_pos = remaining.find('.');
                            if (d_pos != std::string::npos) {
                                part = remaining.substr(0, d_pos);
                                next_part = remaining.substr(d_pos + 1);
                            }
                            sm = cur_st->get_member(part);
                            if (!sm) break;
                            m_offset += sm->offset;
                            m_width = sm->width;
                            if (next_part.empty()) {
                                resolved = true;
                                break;
                            }
                            std::string nfirst = next_part;
                            auto ndp = nfirst.find('.');
                            if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                            const PackedStructType* nst = find_struct_type(sm->type_name, scope);
                            if (!nst || (sm->width > 0 && nst->total_width != sm->width)) {
                                const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                                if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                                if (by_m) nst = by_m;
                            }
                            cur_st = nst;
                            remaining = next_part;
                        }
                        if (resolved) {
                            if (member_node->has_member_select) {
                                if (member_node->is_part_select) {
                                    uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                                    uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                                    uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                    uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                    m_offset += eff_lsb;
                                    m_width = w;
                                } else {
                                    uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                                    if (sm && sm->elem_width > 1) {
                                        int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                        if (rel >= 0) {
                                            m_offset += (uint32_t)(rel * sm->elem_width);
                                            m_width = sm->elem_width;
                                        }
                                    } else {
                                        m_offset += (uint32_t)b_idx;
                                        m_width = 1;
                                    }
                                }
                            }
                            return cur_word.extract_slice(m_offset, m_width);
                        }
                    }
                }
                std::string inst_net = member_node->var_name + "[" + std::to_string(addr) + "]." + member_node->member_name;
                size_t inst_nid = engine.get_net_id(scope, inst_net);
                if (inst_nid != (size_t)-1) {
                    return (preponed_override && inst_nid < preponed_override->size())
                           ? (*preponed_override)[inst_nid]
                           : engine.netlist[inst_nid].value;
                }
                size_t nid = engine.get_net_id(scope, member_node->var_name);
                std::string mem_path = member_node->member_name;
                std::string lookup_vname = member_node->var_name;
                if (nid == (size_t)-1) {
                    auto dpos = member_node->var_name.find('.');
                    if (dpos != std::string::npos) {
                        lookup_vname = member_node->var_name.substr(0, dpos);
                        mem_path = member_node->var_name.substr(dpos + 1) + "." + mem_path;
                        nid = engine.get_net_id(scope, lookup_vname);
                    }
                }
                if (nid == (size_t)-1) {
                    LogicVal p_val;
                    std::string p_key;
                    bool found_p = false;
                    std::string scoped_pv = scope.empty() ? lookup_vname : (scope + "." + lookup_vname);
                    if (engine.param_val_map.count(scoped_pv)) { p_val = engine.param_val_map.at(scoped_pv); p_key = scoped_pv; found_p = true; }
                    else if (engine.param_val_map.count(lookup_vname)) { p_val = engine.param_val_map.at(lookup_vname); p_key = lookup_vname; found_p = true; }
                    else if (current_bp) {
                        for (const auto& pkg : current_bp->active_wildcard_imports) {
                            std::string qn = pkg + "::" + lookup_vname;
                            if (engine.param_val_map.count(qn)) { p_val = engine.param_val_map.at(qn); p_key = qn; found_p = true; break; }
                        }
                    }
                    if (found_p && p_val.width > 0) {
                        auto it_pvdm = engine.var_dimensions.find(p_key);
                        if (it_pvdm == engine.var_dimensions.end()) it_pvdm = engine.var_dimensions.find(lookup_vname);
                        uint32_t ew = 1;
                        int64_t elem_idx = addr;
                        if (it_pvdm != engine.var_dimensions.end() && !it_pvdm->second.dimensions.empty()) {
                            uint32_t d0_sz = (uint32_t)it_pvdm->second.dimensions[0].size();
                            if (d0_sz > 0 && p_val.width >= d0_sz && (p_val.width % d0_sz == 0)) ew = p_val.width / d0_sz;
                            if (it_pvdm->second.dimensions[0].left < it_pvdm->second.dimensions[0].right) {
                                elem_idx = it_pvdm->second.dimensions[0].right - elem_idx;
                            } else if (it_pvdm->second.dimensions[0].low() > 0 && elem_idx >= it_pvdm->second.dimensions[0].low()) {
                                elem_idx -= it_pvdm->second.dimensions[0].low();
                            }
                        }
                        if (elem_idx >= 0 && (uint64_t)(elem_idx * ew) < p_val.width) {
                            LogicVal cur_word = p_val.extract_slice((uint32_t)(elem_idx * ew), ew);
                            std::string tname = engine.var_to_struct_type.count(p_key) ? engine.var_to_struct_type.at(p_key) : (engine.var_to_struct_type.count(lookup_vname) ? engine.var_to_struct_type.at(lookup_vname) : "");
                            const PackedStructType* st = find_struct_type_by_member(tname, mem_path, cur_word.width, scope);
                            if (!st && !tname.empty()) st = find_struct_type(tname, scope);
                            if (st) {
                                const StructMember* sm = st->get_member(mem_path);
                                if (sm) return cur_word.extract_slice(sm->offset, sm->width);
                            }
                        }
                    }
                }
                if (nid != (size_t)-1) {
                    LogicVal net_val = (preponed_override && nid < preponed_override->size())
                                       ? (*preponed_override)[nid]
                                       : engine.netlist[nid].value;
                    std::string full_name = engine.netlist[nid].name;
                    auto it_vdm = engine.var_dimensions.find(full_name);
                    if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(scope.empty() ? lookup_vname : (scope + "." + lookup_vname));
                    if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(lookup_vname);

                    int64_t base_low = 0;
                    uint32_t elem_w = 1;
                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                        base_low = it_vdm->second.dimensions[0].low();
                        if (it_vdm->second.dimensions.size() > 1) {
                            uint32_t stride0 = 1;
                            for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                                stride0 *= (uint32_t)it_vdm->second.dimensions[k].size();
                            }
                            elem_w = stride0;
                        } else if (it_vdm->second.dimensions[0].size() > 0 && net_val.width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                            elem_w = (uint32_t)(net_val.width / it_vdm->second.dimensions[0].size());
                        }
                    }

                    int64_t elem_idx = addr;
                    if (base_low > 0 && elem_idx >= base_low) elem_idx -= base_low;
                    if (elem_idx >= 0 && (elem_idx * elem_w) < net_val.width) {
                        LogicVal cur_word = net_val.extract_slice((uint32_t)(elem_idx * elem_w), elem_w);
                        std::string net_scope = scope;
                        if (nid != (size_t)-1) {
                            auto dot = engine.netlist[nid].name.rfind('.');
                            if (dot != std::string::npos) net_scope = engine.netlist[nid].name.substr(0, dot);
                        }
                        std::string type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(full_name)) {
                                type_name = engine.var_to_struct_type.at(full_name);
                            } else if (engine.var_to_struct_type.count(lookup_vname)) {
                                type_name = engine.var_to_struct_type.at(lookup_vname);
                            } else {
                                std::string cur_s = net_scope;
                                while (!cur_s.empty()) {
                                    std::string cand = cur_s + "." + lookup_vname;
                                    if (engine.var_to_struct_type.count(cand)) {
                                        type_name = engine.var_to_struct_type.at(cand);
                                        break;
                                    }
                                    auto dot = cur_s.rfind('.');
                                    if (dot == std::string::npos) break;
                                    cur_s = cur_s.substr(0, dot);
                                }
                            }
                        }
                        std::string first_part = mem_path;
                        auto dp = first_part.find('.');
                        if (dp != std::string::npos) first_part = first_part.substr(0, dp);

                        const PackedStructType* st = find_struct_type_by_member(type_name, first_part, cur_word.width, net_scope);
                        if (!st) st = find_struct_type_by_member(type_name, first_part, cur_word.width, scope);
                        if (!st && !type_name.empty()) {
                            st = find_struct_type(type_name, net_scope);
                            if (!st) st = find_struct_type(type_name, scope);
                        }
                        if (!st) {
                            st = find_struct_type_by_member(type_name, first_part, 0, net_scope);
                            if (!st) st = find_struct_type_by_member(type_name, first_part, 0, scope);
                            if (st && st->total_width > 0 && net_val.width >= st->total_width && (net_val.width % st->total_width == 0)) {
                                elem_w = st->total_width;
                                cur_word = net_val.extract_slice((uint32_t)(elem_idx * elem_w), elem_w);
                            }
                        }
                        if (!st) {
                            for (const auto& pair : engine.struct_types) {
                                if (pair.second.get_member(first_part)) {
                                    if (cur_word.width > 0 && pair.second.total_width == cur_word.width) {
                                        st = &pair.second;
                                        break;
                                    }
                                }
                            }
                        }
                        if (st) {
                            const PackedStructType* cur_st = st;
                            std::string remaining = mem_path;
                            uint32_t m_offset = 0;
                            uint32_t m_width = cur_word.width;
                            bool resolved = false;
                            const StructMember* sm = nullptr;
                            while (!remaining.empty() && cur_st) {
                                std::string part = remaining;
                                std::string next_part = "";
                                auto d_pos = remaining.find('.');
                                if (d_pos != std::string::npos) {
                                    part = remaining.substr(0, d_pos);
                                    next_part = remaining.substr(d_pos + 1);
                                }
                                sm = cur_st->get_member(part);
                                if (!sm) break;
                                m_offset += sm->offset;
                                m_width = sm->width;
                                if (next_part.empty()) {
                                    resolved = true;
                                    break;
                                }
                                std::string nfirst = next_part;
                                auto ndp = nfirst.find('.');
                                if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                                const PackedStructType* nst = find_struct_type(sm->type_name, net_scope);
                                if (!nst) nst = find_struct_type(sm->type_name, scope);
                                if (!nst || (sm->width > 0 && nst->total_width != sm->width)) {
                                    const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, net_scope);
                                    if (!by_m) by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, net_scope);
                                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                                    if (by_m) nst = by_m;
                                }
                                cur_st = nst;
                                remaining = next_part;
                            }
                            if (resolved) {
                                if (member_node->has_member_select) {
                                    if (member_node->is_part_select) {
                                        uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                                        uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                        uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                        m_offset += eff_lsb;
                                        m_width = w;
                                    } else {
                                        uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                                        if (sm && sm->elem_width > 1) {
                                            int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                            if (rel >= 0) {
                                                m_offset += (uint32_t)(rel * sm->elem_width);
                                                m_width = sm->elem_width;
                                            }
                                        } else {
                                            m_offset += (uint32_t)b_idx;
                                            m_width = 1;
                                        }
                                    }
                                }
                                return cur_word.extract_slice(m_offset, m_width);
                            }
                        }
                    }
                }
            }
        }
        std::string var_name = member_node->var_name;
        std::string member_name = member_node->member_name;

        if (member_name == "first" || member_name == "last" || member_name == "next" ||
            member_name == "prev" || member_name == "num" || member_name == "name") {
            const EnumType* et = nullptr;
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
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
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
            if (!type_name.empty()) {
                std::string scoped_type = scope.empty() ? type_name : (scope + "." + type_name);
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
            if (et) {
                if (member_name == "num") {
                    return LogicVal::make_known(32, (uint64_t)et->members.size());
                } else if (member_name == "first") {
                    return et->first();
                } else if (member_name == "last") {
                    return et->last();
                } else {
                    IdentifierNode id_expr(var_name);
                    LogicVal cur_val = eval(&id_expr, scope);
                    if (member_name == "next") return et->next(cur_val, 1);
                    if (member_name == "prev") return et->prev(cur_val, 1);
                    if (member_name == "name") return LogicVal::make_string(et->get_name(cur_val));
                }
            }
        }

        if (member_name == "index") {
            if (context.has_active_frame()) {
                LocalVar* loc = context.lookup_local(var_name + ".index");
                if (!loc) loc = context.lookup_local(var_name + "_index");
                if (!loc) loc = context.lookup_local("index");
                if (loc) return loc->value;
            }
        }

        if (member_name == "pop_front" || member_name == "pop_back") {
            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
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
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) {
                if (member_name == "pop_front") return q->pop_front();
                else return q->pop_back();
            }
        }

        if (member_name == "size") {
            DynamicArrayObject* da = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                }
            }
            if (!da && current_this && current_this->has_dynamic_array(var_name)) {
                da = current_this->get_dynamic_array(var_name);
            }
            if (!da) da = engine.get_dynamic_array(var_name, scope);
            if (da) return LogicVal::make_known(32, (uint64_t)da->size());

            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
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
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) return LogicVal::make_known(32, (uint64_t)q->size());

            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) return LogicVal::make_known(32, (uint64_t)assoc->size());
        }
        if (member_name == "num") {
            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) return LogicVal::make_known(32, (uint64_t)assoc->size());
        }
        if (member_name == "delete") {
            DynamicArrayObject* da = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                }
            }
            if (!da && current_this && current_this->has_dynamic_array(var_name)) {
                da = current_this->get_dynamic_array(var_name);
            }
            if (!da) da = engine.get_dynamic_array(var_name, scope);
            if (da) { da->delete_all(); return LogicVal::make_known(32, 0); }

            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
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
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) { q->delete_all(); return LogicVal::make_known(32, 0); }

            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) { assoc->delete_all(); return LogicVal::make_known(32, 0); }
        }

        if (member_name == "sum" || member_name == "product" || member_name == "and" || member_name == "or" || member_name == "xor") {
            std::vector<LogicVal> array_elems;
            uint32_t a_elem_width = 32;
            bool a_is_signed = false;
            if (get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed)) {
                return eval_array_reduction(member_name, array_elems, a_elem_width, a_is_signed, nullptr, "item", scope);
            }
        }

        if (member_name == "min" || member_name == "max" ||
            member_name == "unique" || member_name == "unique_index" ||
            member_name == "find" || member_name == "find_index" ||
            member_name == "find_first" || member_name == "find_last" ||
            member_name == "find_first_index" || member_name == "find_last_index") {
            std::vector<LogicVal> array_elems;
            uint32_t a_elem_width = 32;
            bool a_is_signed = false;
            if (get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed)) {
                auto loc_res = eval_array_locator(member_name, array_elems, a_elem_width, a_is_signed, nullptr, "item", scope);
                LogicVal res(a_elem_width, 0, 0);
                res.is_unpacked = true;
                res.unpacked_elements = std::move(loc_res);
                return res;
            }
        }

        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        std::string full_sig = scoped_var + "." + member_name;
        if (engine.net_map.find(full_sig) != engine.net_map.end()) {
            size_t nid = engine.net_map.at(full_sig);
            if (preponed_override && nid < preponed_override->size()) {
                return (*preponed_override)[nid];
            }
            return engine.netlist[nid].value;
        }
        std::string direct_sig = var_name + "." + member_name;
        if (engine.net_map.find(direct_sig) != engine.net_map.end()) {
            size_t nid = engine.net_map.at(direct_sig);
            if (preponed_override && nid < preponed_override->size()) {
                return (*preponed_override)[nid];
            }
            return engine.netlist[nid].value;
        }

        size_t iface_nid = engine.get_net_id(scope, var_name + "." + member_name);
        if (iface_nid != (size_t)-1) {
            LogicVal val = (preponed_override && iface_nid < preponed_override->size()) ? (*preponed_override)[iface_nid] : engine.netlist[iface_nid].value;
            if (member_node->has_member_select) {
                if (member_node->is_part_select) {
                    uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                    uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                    uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                    uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                    return val.extract_slice(eff_lsb, w);
                } else {
                    uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                    return val.extract_slice((uint32_t)b_idx, 1);
                }
            }
            return val;
        }

        if (engine.interface_instances.find(scoped_var) != engine.interface_instances.end() ||
            engine.interface_instances.find(var_name) != engine.interface_instances.end()) {
            std::string resolved_path = (engine.interface_instances.find(scoped_var) != engine.interface_instances.end()) ? scoped_var : var_name;
            uint64_t hid = const_cast<Engine&>(engine).get_or_create_vif_handle(resolved_path, member_name);
            return LogicVal(64, hid, 0);
        }

        VirtualInterfaceHandle vif = const_cast<Engine&>(engine).lookup_virtual_interface(var_name, scope, current_this, current_bp);
        if (vif.is_valid_vif) {
            size_t target_net_id = const_cast<Engine&>(engine).resolve_vif_net_id(vif, member_name);
            if (target_net_id != (size_t)-1) {
                return engine.netlist[target_net_id].value;
            }
        }

        if (var_name == "this" || var_name == "super") {
            if (current_this) {
                if (current_this->class_def && current_this->class_def->has_static_member(member_name)) {
                    return engine.get_class_static_var(current_this->class_type_name, member_name);
                }
                if (current_this->has_virtual_interface(member_name)) {
                    return LogicVal(64, current_this->get_virtual_interface(member_name).id, 0);
                }
                return current_this->get_property(member_name);
            }
            return LogicVal::make_x(32);
        }

        ClassObject* cl_obj = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_class_handle && local->value.aval != 0) {
                cl_obj = engine.get_class_object(local->value.aval).get();
            }
        }
        if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_class_handle && local->value.aval != 0) {
                    cl_obj = engine.get_class_object(local->value.aval).get();
                    break;
                }
            }
        }
        if (!cl_obj) {
            size_t cl_nid = engine.get_net_id(scope, var_name);
            if (cl_nid != (size_t)-1 && engine.netlist[cl_nid].is_class_handle && engine.netlist[cl_nid].value.aval != 0) {
                cl_obj = engine.get_class_object(engine.netlist[cl_nid].value.aval).get();
            }
        }
        if (!cl_obj) {
            std::string ctype = "";
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_class_handle) ctype = local->class_type_name;
            }
            if (ctype.empty() && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_class_handle) { ctype = local->class_type_name; break; }
                }
            }
            if (ctype.empty()) {
                size_t cl_nid = engine.get_net_id(scope, var_name);
                if (cl_nid != (size_t)-1 && engine.netlist[cl_nid].is_class_handle) {
                    ctype = engine.get_class_type(var_name, scope);
                }
            }
            if (!ctype.empty()) {
                auto it_cls = engine.class_defs.find(ctype);
                if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                    return engine.get_class_static_var(ctype, member_name);
                }
                throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle '" + var_name + "' (ctype='" + ctype + "') in scope '" + scope + "' per IEEE 1800-2023 section 8.4");
            }
        }
        if (!cl_obj && var_name.find('[') != std::string::npos) {
            auto b_open = var_name.find('[');
            auto b_close = var_name.find(']', b_open);
            if (b_close != std::string::npos) {
                std::string arr_name = var_name.substr(0, b_open);
                int idx = std::stoi(var_name.substr(b_open + 1, b_close - b_open - 1));
                LocalVar* loc = nullptr;
                if (context.has_active_frame()) loc = context.lookup_local(arr_name);
                if (!loc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        loc = it->local_frame.get_var(arr_name);
                        if (loc) break;
                    }
                }
                if (loc) {
                    if (loc->is_unpacked_array) {
                        if (idx >= 0 && idx < (int)loc->unpacked_elements.size()) {
                            cl_obj = engine.get_class_object(loc->unpacked_elements[idx].aval).get();
                        }
                    } else if (loc->is_dynamic_array) {
                        if (idx >= 0 && idx < (int)loc->dyn_array_data.elements.size()) {
                            cl_obj = engine.get_class_object(loc->dyn_array_data.elements[idx].aval).get();
                        }
                    } else if (loc->is_queue) {
                        if (idx >= 0 && idx < (int)loc->queue_data.elements.size()) {
                            cl_obj = engine.get_class_object(loc->queue_data.elements[idx].aval).get();
                        }
                    }
                }
                if (!cl_obj) {
                    size_t dpos = arr_name.find('.');
                    std::string base_net = (dpos != std::string::npos) ? arr_name.substr(0, dpos) : arr_name;
                    std::string sub_mem = (dpos != std::string::npos) ? arr_name.substr(dpos + 1) : "";
                    size_t nid = engine.get_net_id(scope, base_net);
                    if (nid != (size_t)-1 && !sub_mem.empty()) {
                        std::string tname = engine.netlist[nid].type_name;
                        if (tname.empty()) {
                            std::string fn = engine.netlist[nid].name;
                            if (engine.var_to_struct_type.count(fn)) tname = engine.var_to_struct_type.at(fn);
                            else if (engine.var_to_struct_type.count(base_net)) tname = engine.var_to_struct_type.at(base_net);
                        }
                        const PackedStructType* st = nullptr;
                        if (!tname.empty()) {
                            std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                            if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                            else if (engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                        }
                        if (st) {
                            const StructMember* sm = st->get_member(sub_mem);
                            if (sm) {
                                uint32_t prefix_offset = sm->offset;
                                uint32_t elem_w = sm->width;
                                const PackedStructType* elem_st = nullptr;
                                if (!sm->type_name.empty()) {
                                    std::string stn = scope.empty() ? sm->type_name : (scope + "." + sm->type_name);
                                    if (engine.struct_types.count(stn)) elem_st = &engine.struct_types.at(stn);
                                    else if (engine.struct_types.count(sm->type_name)) elem_st = &engine.struct_types.at(sm->type_name);
                                    if (elem_st && elem_st->total_width > 0) elem_w = elem_st->total_width;
                                }
                                uint32_t eff_offset = prefix_offset + (uint32_t)(idx * elem_w);
                                uint32_t eff_width = elem_w;
                                if (elem_st) {
                                    const StructMember* inner_sm = elem_st->get_member(member_name);
                                    if (inner_sm) {
                                        eff_offset += inner_sm->offset;
                                        eff_width = inner_sm->width;
                                    }
                                }
                                return engine.netlist[nid].value.extract_slice(eff_offset, eff_width);
                            }
                        }
                    }
                }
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
        if (cl_obj) {
            if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_name)) {
                return engine.get_class_static_var(cl_obj->class_type_name, member_name);
            }
            return cl_obj->get_property(member_name);
        }

        size_t cb_id = engine.get_clocking_block_id(var_name, scope);
        if (cb_id != (size_t)-1) {
            const auto& cb = engine.clocking_blocks[cb_id];
            auto it = cb.signals.find(member_name);
            if (it != cb.signals.end()) {
                if (it->second.direction == "input" || it->second.direction == "inout") {
                    return it->second.sampled_value;
                }
                if (it->second.net_id < engine.netlist.size()) {
                    return engine.netlist[it->second.net_id].value;
                }
            }
        }

        std::string full_hier = var_name + "." + member_name;
        {
            std::string cur_s = scope;
            while (true) {
                std::string check_key = cur_s.empty() ? full_hier : (cur_s + "." + full_hier);
                if (engine.param_val_map.count(check_key)) {
                    return engine.param_val_map.at(check_key);
                }
                if (engine.param_map.count(check_key)) {
                    return LogicVal::make_known(32, engine.param_map.at(check_key));
                }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
        }
        size_t nid = engine.get_net_id(scope, full_hier);
        if (nid != (size_t)-1) {
            return engine.netlist[nid].value;
        }

        // Handle nested struct member access like "axi_ariane_req.ar.addr" or "zetraa_dut.axi_ariane_req.ar.addr"
        std::string walk_member = member_name;
        LogicVal var_val;
        bool have_base_val = false;
        std::string base_var_name = var_name;
        std::string type_name = "";

        if (var_name.find('.') != std::string::npos) {
            size_t base_nid = engine.get_net_id(scope, var_name);
            if (base_nid == (size_t)-1) {
                std::string probe = var_name;
                while (true) {
                    auto dpos = probe.rfind('.');
                    if (dpos == std::string::npos) break;
                    probe = probe.substr(0, dpos);
                    size_t cand_nid = engine.get_net_id(scope, probe);
                    if (cand_nid != (size_t)-1) {
                        base_nid = cand_nid;
                        base_var_name = probe;
                        walk_member = full_hier.substr(probe.size() + 1);
                        break;
                    }
                }
            }
            if (base_nid != (size_t)-1) {
                var_val = engine.netlist[base_nid].value;
                type_name = engine.netlist[base_nid].type_name;
                have_base_val = true;
            }
        }

        if (!have_base_val) {
            IdentifierNode id_expr(var_name);
            var_val = eval(&id_expr, scope);
        }

        if (type_name.empty() && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(base_var_name);
                if (local && !local->type_name.empty()) {
                    type_name = local->type_name;
                    break;
                }
            }
        }
        if (type_name.empty() && context.has_active_frame()) {
            LocalVar* local = context.lookup_local(base_var_name);
            if (local && !local->type_name.empty()) type_name = local->type_name;
        }
        if (type_name.empty()) {
            std::string cur_s = scope;
            while (true) {
                std::string s = cur_s.empty() ? base_var_name : (cur_s + "." + base_var_name);
                if (engine.var_to_struct_type.count(s)) {
                    type_name = engine.var_to_struct_type.at(s);
                    break;
                }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
            if (type_name.empty()) {
                std::string base_scoped = scope.empty() ? base_var_name : (scope + "." + base_var_name);
                if (engine.net_map.find(base_scoped) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(base_scoped)].type_name;
                } else if (engine.net_map.find(base_var_name) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(base_var_name)].type_name;
                }
            }
        }

        std::string first_mem = walk_member;
        auto first_dot = walk_member.find('.');
        if (first_dot != std::string::npos) first_mem = walk_member.substr(0, first_dot);

        const PackedStructType* st = find_struct_type_by_member(type_name, first_mem, var_val.width, scope);
        if (!st && !scoped_var.empty() && base_var_name == var_name) {
            st = find_struct_type_by_member(scoped_var, first_mem, var_val.width, scope);
        }
        if (!st && !base_var_name.empty()) {
            st = find_struct_type_by_member(base_var_name, first_mem, var_val.width, scope);
        }

        if (st) {
            std::string pkg_prefix = "";
            auto pkg_col = type_name.find("::");
            if (pkg_col != std::string::npos) {
                pkg_prefix = type_name.substr(0, pkg_col + 2);
            }
            const PackedStructType* cur_st = st;
            std::string remaining = walk_member;
            uint32_t m_offset = 0;
            uint32_t m_width = var_val.width;
            bool resolved = false;
            const StructMember* sm = nullptr;
            while (!remaining.empty() && cur_st) {
                std::string part = remaining;
                std::string next_part = "";
                auto d_pos = remaining.find('.');
                if (d_pos != std::string::npos) {
                    part = remaining.substr(0, d_pos);
                    next_part = remaining.substr(d_pos + 1);
                }
                if (cur_st->is_tagged && cur_st->tag_bits > 0) {
                    LogicVal current_tag = var_val.extract_slice(cur_st->payload_width, cur_st->tag_bits);
                    int expected_idx = cur_st->get_member_index(part);
                    if ((int)current_tag.aval != expected_idx) {
                        throw std::runtime_error("Member access of tagged union when tag is not active: '" + part + "' per IEEE 1800-2023 11.9");
                    }
                }
                sm = cur_st->get_member(part);
                if (!sm) break;
                m_offset += sm->offset;
                m_width = sm->width;
                if (next_part.empty()) {
                    resolved = true;
                    break;
                }
                const PackedStructType* next_st = nullptr;
                if (!pkg_prefix.empty() && sm->type_name.find("::") == std::string::npos) {
                    next_st = find_struct_type(pkg_prefix + sm->type_name, scope);
                }
                if (!next_st || (sm->width > 0 && next_st->total_width != sm->width)) {
                    next_st = find_struct_type(sm->type_name, scope);
                }
                if (!next_st || (sm->width > 0 && next_st->total_width != sm->width)) {
                    std::string nfirst = next_part;
                    auto ndp = nfirst.find('.');
                    if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                    const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                    if (by_m) next_st = by_m;
                }
                cur_st = next_st;
                remaining = next_part;
            }
            if (resolved && sm) {
                if (member_node->has_member_select) {
                    if (member_node->is_part_select) {
                        uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                        uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                        uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        m_offset += eff_lsb;
                        m_width = w;
                    } else {
                        uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                        if (sm && sm->elem_width > 1) {
                            int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                            if (rel >= 0) {
                                m_offset += (uint32_t)(rel * sm->elem_width);
                                m_width = sm->elem_width;
                            }
                        } else {
                            m_offset += (uint32_t)b_idx;
                            m_width = 1;
                        }
                    }
                }
                if (sm->width == 0) {
                    return LogicVal(0, 0, 0);
                }
                return var_val.extract_slice(m_offset, m_width);
            }
        }

        // Upward scope search in param_val_map and param_map
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string scoped_id = cur_s + "." + var_name + "." + member_name;
            if (engine.param_val_map.count(scoped_id)) {
                return engine.param_val_map.at(scoped_id);
            }
            if (engine.param_map.count(scoped_id)) {
                return LogicVal::make_known(32, engine.param_map.at(scoped_id));
            }
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        std::string plain_id = var_name + "." + member_name;
        if (engine.param_val_map.count(plain_id)) {
            return engine.param_val_map.at(plain_id);
        }
        if (engine.param_map.count(plain_id)) {
            return LogicVal::make_known(32, engine.param_map.at(plain_id));
        }
        if (engine.param_val_map.count(member_name)) {
            return engine.param_val_map.at(member_name);
        }
        if (engine.param_map.count(member_name)) {
            return LogicVal::make_known(32, engine.param_map.at(member_name));
        }
        if (Lexer::global_defines.count("RV_" + member_name)) {
            try {
                uint64_t v = std::stoull(Lexer::global_defines.at("RV_" + member_name), nullptr, 0);
                return LogicVal::make_known(32, v);
            } catch (...) {}
        }
        if (Lexer::global_defines.count(member_name)) {
            try {
                uint64_t v = std::stoull(Lexer::global_defines.at(member_name), nullptr, 0);
                return LogicVal::make_known(32, v);
            } catch (...) {}
        }

        return LogicVal::make_x(1);
    }

    handled = false;
    return LogicVal::make_x(1);
}
