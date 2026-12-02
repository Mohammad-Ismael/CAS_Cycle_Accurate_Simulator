#include "elaborator_internal.hpp"

uint32_t Elaborator::get_type_width(const std::string& tname, const std::string& sc) const {
        if (tname.empty()) return 1;
        if (!sc.empty()) {
            std::string cur_s = sc;
            while (true) {
                std::string scoped = cur_s.empty() ? tname : (cur_s + "." + tname);
                auto it_st = result.struct_types.find(scoped);
                if (it_st != result.struct_types.end()) return it_st->second.total_width;
                auto it_sim = result.simple_types.find(scoped);
                if (it_sim != result.simple_types.end()) return it_sim->second.width;
                auto it_enum = result.enum_types.find(scoped);
                if (it_enum != result.enum_types.end()) return it_enum->second.width;
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
        }
        if (const PackedStructType* st = find_struct_type(tname, sc)) {
            return st->total_width;
        }
        auto it_sim = result.simple_types.find(tname);
        if (it_sim != result.simple_types.end()) return it_sim->second.width;
        auto it_enum = result.enum_types.find(tname);
        if (it_enum != result.enum_types.end()) {
            return it_enum->second.width;
        }
        return resolve_type_width(tname);
}

void Elaborator::elaborate_module_params_and_types(ModuleNode* mod, const std::string& scope,
                                                   const std::vector<ParamOverride>* overrides,
                                                   const std::string& parent_scope,
                                                   std::ostream* debug_out) {
    std::string eff_tu = !mod->timeunit_val.empty() ? mod->timeunit_val : mod->default_timescale_unit;
    if (eff_tu.empty()) eff_tu = !Parser::global_timeunit_val.empty() ? Parser::global_timeunit_val : Lexer::global_time_unit_str;
    std::string eff_tp = !mod->timeprecision_val.empty() ? mod->timeprecision_val : mod->default_timescale_prec;
    if (eff_tp.empty()) eff_tp = !Parser::global_timeprec_val.empty() ? Parser::global_timeprec_val : Lexer::global_time_precision_str;
    result.timescale_map[mod->name] = {eff_tu, eff_tp};
    result.timescale_map[scope] = {eff_tu, eff_tp};
    if (mod->has_compilation_unit_timeunit || !mod->timeunit_val.empty()) {
        result.scopes_with_timeunit.insert(mod->name);
        result.scopes_with_timeunit.insert(scope);
    }
    for (const auto& kv : mod->nested_timescales) {
        std::string ntu = !kv.second.first.empty() ? kv.second.first : eff_tu;
        std::string ntp = !kv.second.second.empty() ? kv.second.second : eff_tp;
        result.timescale_map[mod->name + "." + kv.first] = {ntu, ntp};
        result.timescale_map[scope + "." + kv.first] = {ntu, ntp};
    }

    // Bind wildcard package imports
    for (const auto& pkg_name : mod->wildcard_imports) {
        auto it = Parser::global_packages.find(pkg_name);
        if (it != Parser::global_packages.end()) {
            const auto& pkg = it->second;
            for (const auto& p : pkg->parameters) {
                bool local_decl = false;
                for (const auto& lp : mod->parameters) { if (lp.name == p.name) { local_decl = true; break; } }
                if (local_decl) continue;
                bool has_pkg_vdm = result.var_dimensions.count(pkg_name + "::" + p.name) > 0;
                LogicVal lval = (has_pkg_vdm && result.param_val_map.count(pkg_name + "::" + p.name))
                    ? result.param_val_map.at(pkg_name + "::" + p.name)
                    : eval_const_logic_val(p.default_expr.get(), scope, p.type_name);
                result.param_val_map[scope + "." + p.name] = lval;
                result.param_val_map[p.name] = lval;
                result.param_map[scope + "." + p.name] = lval.aval;
                if (parent_scope.empty()) result.param_map[p.name] = lval.aval;
                if (has_pkg_vdm) {
                    if (!p.type_name.empty()) {
                        result.var_to_struct_type[scope + "." + p.name] = p.type_name;
                        if (parent_scope.empty()) result.var_to_struct_type[p.name] = p.type_name;
                    }
                    result.var_dimensions[scope + "." + p.name] = result.var_dimensions.at(pkg_name + "::" + p.name);
                }
            }
            for (const auto& p : pkg->param_constants) {
                bool local_decl = false;
                for (const auto& lp : mod->parameters) { if (lp.name == p.first) { local_decl = true; break; } }
                if (local_decl) continue;
                if (result.param_map.find(scope + "." + p.first) == result.param_map.end()) {
                    result.param_map[scope + "." + p.first] = p.second;
                    if (parent_scope.empty()) result.param_map[p.first] = p.second;
                }
            }
            for (const auto& m : pkg->enum_constant_map) {
                bool local_decl = false;
                for (const auto& lp : mod->parameters) { if (lp.name == m.first) { local_decl = true; break; } }
                for (const auto& sig : mod->signals) { if (sig.name == m.first) { local_decl = true; break; } }
                if (local_decl) continue;
                result.enum_constant_map[scope + "." + m.first] = m.second;
                if (parent_scope.empty()) result.enum_constant_map[m.first] = m.second;
            }
            for (const auto& fn : pkg->functions) {
                bool local_decl = false;
                for (const auto& lfn : mod->functions) { if (lfn->name == fn->name) { local_decl = true; break; } }
                if (local_decl) continue;
                result.function_map[scope + "." + fn->name] = fn.get();
                if (parent_scope.empty()) result.function_map[fn->name] = fn.get();
            }
            for (const auto& t : pkg->tasks) {
                bool local_decl = false;
                for (const auto& lt : mod->tasks) { if (lt->name == t->name) { local_decl = true; break; } }
                if (local_decl) continue;
                result.task_map[scope + "." + t->name] = t.get();
                if (parent_scope.empty()) result.task_map[t->name] = t.get();
            }
            for (const auto& s : pkg->signals) {
                bool local_decl = false;
                for (const auto& lsig : mod->signals) { if (lsig.name == s.name) { local_decl = true; break; } }
                if (!local_decl) {
                    for (const auto& lp : mod->ports) { if (lp.name == s.name) { local_decl = true; break; } }
                }
                if (local_decl) continue;
                auto nit = result.net_map.find(pkg_name + "::" + s.name);
                if (nit != result.net_map.end()) {
                    result.net_map[scope + "." + s.name] = nit->second;
                    if (parent_scope.empty()) result.net_map[s.name] = nit->second;
                }
                if (!s.type_name.empty()) {
                    result.var_to_struct_type[scope + "." + s.name] = s.type_name;
                    if (parent_scope.empty()) result.var_to_struct_type[s.name] = s.type_name;
                }
                if (s.is_dynamic_array) {
                    auto dait = result.dynamic_array_map.find(pkg_name + "::" + s.name);
                    if (dait != result.dynamic_array_map.end()) {
                        result.dynamic_array_map[scope + "." + s.name] = dait->second;
                        if (parent_scope.empty()) result.dynamic_array_map[s.name] = dait->second;
                    }
                }
                if (s.is_class_handle) {
                    result.class_handle_names.insert(scope + "." + s.name);
                    if (parent_scope.empty()) result.class_handle_names.insert(s.name);
                    result.var_to_class_type[scope + "." + s.name] = s.class_type_name;
                    if (parent_scope.empty()) result.var_to_class_type[s.name] = s.class_type_name;
                }
            }
        }
    }

    // Bind explicit package imports
    for (const auto& kv : mod->explicit_imports) {
        const std::string& item_name = kv.first;
        const std::string& pkg_name = kv.second.first;
        auto it = Parser::global_packages.find(pkg_name);
        if (it != Parser::global_packages.end()) {
            const auto& pkg = it->second;
            for (const auto& p : pkg->parameters) {
                if (p.name == item_name) {
                    LogicVal lval = eval_const_logic_val(p.default_expr.get(), scope);
                    result.param_val_map[scope + "." + item_name] = lval;
                    result.param_val_map[item_name] = lval;
                    result.param_map[scope + "." + item_name] = lval.aval;
                    if (parent_scope.empty()) result.param_map[item_name] = lval.aval;
                    break;
                }
            }
            if (pkg->signal_map.count(item_name)) {
                auto nit = result.net_map.find(pkg_name + "::" + item_name);
                if (nit != result.net_map.end()) {
                    result.net_map[scope + "." + item_name] = nit->second;
                    if (parent_scope.empty()) result.net_map[item_name] = nit->second;
                }
                const auto& s = pkg->signals[pkg->signal_map.at(item_name)];
                if (!s.type_name.empty()) {
                    result.var_to_struct_type[scope + "." + item_name] = s.type_name;
                    if (parent_scope.empty()) result.var_to_struct_type[item_name] = s.type_name;
                }
                if (s.is_dynamic_array) {
                    auto dait = result.dynamic_array_map.find(pkg_name + "::" + item_name);
                    if (dait != result.dynamic_array_map.end()) {
                        result.dynamic_array_map[scope + "." + item_name] = dait->second;
                        if (parent_scope.empty()) result.dynamic_array_map[item_name] = dait->second;
                    }
                }
            }
            if (pkg->param_constants.count(item_name)) {
                result.param_map[scope + "." + item_name] = pkg->param_constants.at(item_name);
                if (parent_scope.empty()) result.param_map[item_name] = pkg->param_constants.at(item_name);
            }
            if (pkg->enum_constant_map.count(item_name)) {
                result.enum_constant_map[scope + "." + item_name] = pkg->enum_constant_map.at(item_name);
                if (parent_scope.empty()) result.enum_constant_map[item_name] = pkg->enum_constant_map.at(item_name);
            }
            if (pkg->function_map.count(item_name)) {
                result.function_map[scope + "." + item_name] = pkg->function_map.at(item_name);
                if (parent_scope.empty()) result.function_map[item_name] = pkg->function_map.at(item_name);
            }
            if (pkg->task_map.count(item_name)) {
                result.task_map[scope + "." + item_name] = pkg->task_map.at(item_name);
                if (parent_scope.empty()) result.task_map[item_name] = pkg->task_map.at(item_name);
            }
        }
    }

    for (const auto& td : mod->typedefs) {
        if (td && td->enum_type) {
            EnumType et;
            et.name = td->type_name;
            et.width = td->enum_type->base_width;
            et.is_signed = td->enum_type->is_signed;
            for (const auto& m : td->enum_type->members) {
                et.members.push_back({m.first, m.second});
                result.enum_constant_map[m.first] = m.second;
                result.enum_constant_map[scope + "." + m.first] = m.second;
            }
            result.enum_types[td->type_name] = et;
            result.enum_types[scope + "." + td->type_name] = et;
        }
    }

    for (const auto& kv : mod->enum_typedefs) {
        if (kv.second && result.enum_types.find(kv.first) == result.enum_types.end()) {
            EnumType et;
            et.name = kv.first;
            et.width = kv.second->base_width;
            et.is_signed = kv.second->is_signed;
            for (const auto& m : kv.second->members) {
                et.members.push_back({m.first, m.second});
                result.enum_constant_map[m.first] = m.second;
                result.enum_constant_map[scope + "." + m.first] = m.second;
            }
            result.enum_types[kv.first] = et;
            result.enum_types[scope + "." + kv.first] = et;
        }
    }

    for (const auto& td : mod->typedefs) {
        if (td && td->struct_type) {
            PackedStructType st;
            st.name = td->type_name;
            st.is_signed = td->struct_type->is_signed;
            st.total_width = td->struct_type->total_width;
            st.is_union = td->struct_type->is_union;
            st.is_tagged = td->struct_type->is_tagged;
            st.tag_bits = td->struct_type->tag_bits;
            st.payload_width = td->struct_type->payload_width;

            size_t n = td->struct_type->members.size();
            std::vector<uint32_t> offsets(n, 0);
            uint32_t running_offset = 0;
            if (st.is_union) {
                for (size_t i = 0; i < n; ++i) {
                    offsets[i] = 0;
                }
            } else {
                for (int i = (int)n - 1; i >= 0; --i) {
                    offsets[i] = running_offset;
                    running_offset += td->struct_type->members[i].width;
                }
                if (st.total_width == 0) {
                    st.total_width = running_offset;
                }
            }

            for (size_t i = 0; i < n; ++i) {
                const auto& mn = td->struct_type->members[i];
                StructMember sm;
                sm.name = mn.name;
                sm.width = mn.width;
                sm.offset = offsets[i];
                sm.is_signed = mn.is_signed;
                sm.type_name = mn.type_name;
                sm.msb = mn.msb;
                sm.lsb = mn.lsb;
                sm.elem_width = mn.elem_width;
                sm.outer_low = mn.outer_low;
                sm.default_expr = mn.default_value;
                st.members.push_back(sm);
            }
            result.struct_types[td->type_name] = st;
            result.struct_types[scope + "." + td->type_name] = st;
        }
        if (!td->base_type.empty()) {
            if (td->is_unpacked_array) {
                UnpackedArrayTypeInfo uinfo;
                uinfo.name = td->type_name;
                uinfo.elem_type = td->elem_type.empty() ? td->base_type : td->elem_type;
                uinfo.elem_width = td->elem_width ? td->elem_width : (td->width ? td->width : 1);
                uinfo.elem_signed = td->elem_signed;
                uinfo.array_size = td->array_size;
                uinfo.start_idx = td->arr_start_idx;
                uinfo.end_idx = td->arr_end_idx;
                result.unpacked_array_types[td->type_name] = uinfo;
                result.unpacked_array_types[scope + "." + td->type_name] = uinfo;
            } else if (!td->is_dynamic_array) {
                SimpleTypeInfo sinfo;
                sinfo.name = td->type_name;
                sinfo.base_type = td->base_type;
                sinfo.width = td->width;
                sinfo.is_signed = td->is_signed;
                result.simple_types[td->type_name] = sinfo;
                result.simple_types[scope + "." + td->type_name] = sinfo;
            } else {
                UnpackedArrayTypeInfo uinfo;
                uinfo.name = td->type_name;
                uinfo.elem_type = td->elem_type.empty() ? td->base_type : td->elem_type;
                uinfo.elem_width = td->elem_width ? td->elem_width : (td->width ? td->width : 1);
                uinfo.elem_signed = td->elem_signed;
                uinfo.array_size = 0;
                result.unpacked_array_types[td->type_name] = uinfo;
                result.unpacked_array_types[scope + "." + td->type_name] = uinfo;
            }
        }
    }

    for (const auto& pair : mod->struct_typedefs) {
        const std::string& st_name = pair.first;
        const auto& st_node = pair.second;
        if (!st_node) continue;
        if (result.struct_types.find(scope + "." + st_name) != result.struct_types.end()) continue;

        PackedStructType st;
        st.name = st_name;
        st.is_signed = st_node->is_signed;
        st.is_union = st_node->is_union;
        st.is_tagged = st_node->is_tagged;
        st.tag_bits = st_node->tag_bits;
        st.payload_width = st_node->payload_width;

        size_t n = st_node->members.size();
        std::vector<uint32_t> member_widths(n, 1);
        std::vector<uint32_t> member_ew(n, 1);
        std::vector<int64_t> member_msb(n, 0);
        std::vector<int64_t> member_lsb(n, 0);
        std::vector<int64_t> member_olow(n, 0);
        for (size_t i = 0; i < n; ++i) {
            const auto& mn = st_node->members[i];
            uint32_t mw = mn.width;
            uint32_t ew = mn.elem_width;
            int64_t m_msb = mn.msb;
            int64_t m_lsb = mn.lsb;
            int64_t m_olow = mn.outer_low;
            uint32_t base_tw = 1;
            if (!mn.type_name.empty()) {
                const PackedStructType* inner_st = find_struct_type(mn.type_name, scope);
                if (inner_st && inner_st->total_width > 0) base_tw = inner_st->total_width;
                else {
                    uint32_t tw = resolve_type_width(mn.type_name);
                    if (tw > 0) base_tw = tw;
                }
            }
            if (mn.msb_expr) {
                try {
                    int64_t m = eval_const_signed_val(eval_const_expr(mn.msb_expr.get(), scope));
                    int64_t l = mn.lsb_expr ? eval_const_signed_val(eval_const_expr(mn.lsb_expr.get(), scope)) : 0;
                    if (m >= 0 && l >= 0 && std::abs(m - l) < 65536) {
                        uint32_t dim_sz = (uint32_t)(std::abs(m - l) + 1);
                        mw = dim_sz;
                        m_msb = m;
                        m_lsb = l;
                        m_olow = std::min(m, l);
                        if (mn.elem_width > 1) { mw *= mn.elem_width; ew = mn.elem_width; }
                        else if (base_tw > 1) { mw *= base_tw; ew = base_tw; }
                        else if (mn.width > mw && mn.width % mw == 0) { ew = mn.width / dim_sz; mw = mn.width; }
                    }
                } catch (...) {}
            } else if (!mn.type_name.empty()) {
                mw = base_tw;
            }
            if (mw > 65536) mw = 1;
            member_widths[i] = mw;
            member_ew[i] = ew;
            member_msb[i] = m_msb;
            member_lsb[i] = m_lsb;
            member_olow[i] = m_olow;
        }

        std::vector<uint32_t> offsets(n, 0);
        uint32_t running_offset = 0;
        if (st.is_union) {
            for (size_t i = 0; i < n; ++i) offsets[i] = 0;
            uint32_t max_w = 0;
            for (uint32_t mw : member_widths) if (mw > max_w) max_w = mw;
            st.payload_width = max_w;
            st.total_width = st.is_tagged ? (st.tag_bits + max_w) : max_w;
        } else {
            for (int i = (int)n - 1; i >= 0; --i) {
                offsets[i] = running_offset;
                running_offset += member_widths[i];
            }
            st.total_width = running_offset;
        }

        for (size_t i = 0; i < n; ++i) {
            const auto& mn = st_node->members[i];
            StructMember sm;
            sm.name = mn.name;
            sm.width = member_widths[i];
            sm.offset = offsets[i];
            sm.is_signed = mn.is_signed;
            sm.type_name = mn.type_name;
            sm.msb = member_msb[i];
            sm.lsb = member_lsb[i];
            sm.elem_width = member_ew[i];
            sm.outer_low = member_olow[i];
            if (sm.elem_width <= 1 && !mn.msb_expr && !mn.type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(mn.type_name);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint32_t d0_sz = (uint32_t)tmeta->dimensions[0].size();
                    if (d0_sz > 0 && sm.width >= d0_sz && (sm.width % d0_sz == 0)) {
                        sm.elem_width = sm.width / d0_sz;
                        sm.msb = tmeta->dimensions[0].left;
                        sm.lsb = tmeta->dimensions[0].right;
                        sm.outer_low = tmeta->dimensions[0].low();
                    }
                }
            }
            sm.default_expr = mn.default_value;
            st.members.push_back(sm);
        }
        result.struct_types[st_name] = st;
        result.struct_types[scope + "." + st_name] = st;
    }

    for (const auto& pair : Parser::global_struct_typedefs) {
        const std::string& st_name = pair.first;
        const auto& st_node = pair.second;
        if (!st_node) continue;
        if (result.struct_types.find(st_name) != result.struct_types.end()) continue;

        PackedStructType st;
        st.name = st_name;
        st.is_signed = st_node->is_signed;
        st.total_width = st_node->total_width;
        st.is_union = st_node->is_union;
        st.is_tagged = st_node->is_tagged;
        st.tag_bits = st_node->tag_bits;
        st.payload_width = st_node->payload_width;

        size_t n = st_node->members.size();
        std::vector<uint32_t> offsets(n, 0);
        uint32_t running_offset = 0;
        if (st.is_union) {
            for (size_t i = 0; i < n; ++i) offsets[i] = 0;
        } else {
            for (int i = (int)n - 1; i >= 0; --i) {
                offsets[i] = running_offset;
                running_offset += st_node->members[i].width;
            }
            if (st.total_width == 0) st.total_width = running_offset;
        }

        for (size_t i = 0; i < n; ++i) {
            const auto& mn = st_node->members[i];
            StructMember sm;
            sm.name = mn.name;
            sm.width = mn.width;
            sm.offset = offsets[i];
            sm.is_signed = mn.is_signed;
            sm.type_name = mn.type_name;
            sm.msb = mn.msb;
            sm.lsb = mn.lsb;
            sm.elem_width = mn.elem_width;
            sm.outer_low = mn.outer_low;
            if (sm.elem_width <= 1 && mn.msb_expr) {
                uint32_t base_tw = 1;
                if (!mn.type_name.empty()) {
                    const PackedStructType* inner_st = find_struct_type(mn.type_name, scope);
                    if (inner_st && inner_st->total_width > 0) base_tw = inner_st->total_width;
                    else {
                        uint32_t tw = resolve_type_width(mn.type_name);
                        if (tw > 0) base_tw = tw;
                    }
                }
                uint32_t dim_sz = (uint32_t)(std::abs(mn.msb - mn.lsb) + 1);
                if (base_tw > 1) sm.elem_width = base_tw;
                else if (dim_sz > 1 && sm.width > dim_sz && sm.width % dim_sz == 0) sm.elem_width = sm.width / dim_sz;
            } else if (sm.elem_width <= 1 && !mn.msb_expr && !mn.type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(mn.type_name);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint32_t d0_sz = (uint32_t)tmeta->dimensions[0].size();
                    if (d0_sz > 0 && sm.width >= d0_sz && (sm.width % d0_sz == 0)) {
                        sm.elem_width = sm.width / d0_sz;
                        sm.msb = tmeta->dimensions[0].left;
                        sm.lsb = tmeta->dimensions[0].right;
                        sm.outer_low = tmeta->dimensions[0].low();
                    }
                }
            }
            sm.default_expr = mn.default_value;
            st.members.push_back(sm);
        }
        result.struct_types[st_name] = st;
    }

    for (auto& f : mod->functions) {
        f->scope = scope;
        result.function_map[scope + "." + f->name] = f.get();
        result.function_map[f->name] = f.get();
    }

    size_t non_local_param_idx = 0;
    std::unordered_set<std::string> overridden_type_params;
    auto bind_type_param = [&](const std::string& ov_t, const std::string& eval_scope, const std::string& param_name) {
        auto lb = ov_t.find('[');
        auto rb = ov_t.rfind(']');
        if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
            std::string base_t = ov_t.substr(0, lb);
            while (!base_t.empty() && isspace(base_t.front())) base_t.erase(base_t.begin());
            while (!base_t.empty() && isspace(base_t.back())) base_t.pop_back();
            std::string range_s = ov_t.substr(lb + 1, rb - lb - 1);
            auto col = range_s.find(':');
            if (col != std::string::npos) {
                std::string msb_s = range_s.substr(0, col);
                std::string lsb_s = range_s.substr(col + 1);
                while (!msb_s.empty() && isspace(msb_s.front())) msb_s.erase(msb_s.begin());
                while (!msb_s.empty() && isspace(msb_s.back())) msb_s.pop_back();
                while (!lsb_s.empty() && isspace(lsb_s.front())) lsb_s.erase(lsb_s.begin());
                while (!lsb_s.empty() && isspace(lsb_s.back())) lsb_s.pop_back();
                uint32_t w = 1;
                int64_t m_v = 0, l_v = 0;
                try {
                    Lexer msb_lex("msb", msb_s);
                    Parser msb_parser(msb_lex);
                    auto m_expr = msb_parser.parse_expression();
                    Lexer lsb_lex("lsb", lsb_s);
                    Parser lsb_parser(lsb_lex);
                    auto l_expr = lsb_parser.parse_expression();
                    m_v = (int64_t)eval_const_expr(m_expr.get(), eval_scope);
                    l_v = (int64_t)eval_const_expr(l_expr.get(), eval_scope);
                    w = (uint32_t)(std::abs(m_v - l_v) + 1);
                } catch (...) {}
                uint32_t bw = 1;
                if (!base_t.empty() && base_t != "logic" && base_t != "bit" && base_t != "reg") {
                    const PackedStructType* st_base = find_struct_type(base_t, eval_scope);
                    if (st_base && st_base->total_width > 0) {
                        bw = st_base->total_width;
                    } else {
                        uint32_t resolved = 0;
                        std::string cur_s = eval_scope;
                        while (!cur_s.empty()) {
                            auto it_st = result.simple_types.find(cur_s + "." + base_t);
                            if (it_st != result.simple_types.end() && it_st->second.width > 0) {
                                resolved = it_st->second.width;
                                break;
                            }
                            auto dot = cur_s.rfind('.');
                            cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                        }
                        if (resolved == 0) resolved = resolve_type_width(base_t);
                        if (resolved > 0) bw = resolved;
                    }
                }
                w *= bw;
                Parser::global_simple_typedefs[scope + "." + param_name] = w;
                Parser::global_simple_typedefs[param_name] = w;
                SimpleTypeInfo sinfo; sinfo.name = param_name; sinfo.width = w;
                result.simple_types[scope + "." + param_name] = sinfo;
                result.simple_types[param_name] = sinfo;
                VariableDimMetadata svdm;
                svdm.name = scope + "." + param_name;
                svdm.dimensions.push_back(ArrayDimInfo{m_v, l_v, false, false, false});
                if (bw > 1) svdm.dimensions.push_back(ArrayDimInfo{(int64_t)bw - 1, 0, false, false, false});
                svdm.is_vector_or_array = true;
                result.var_dimensions[scope + "." + param_name] = svdm;
                result.var_dimensions[param_name] = svdm;
                result.var_to_struct_type[scope + "." + param_name] = ov_t;
                result.var_to_struct_type[param_name] = ov_t;
                return;
            }
        }
        uint32_t tw = 0;
        const PackedStructType* st_ov = find_struct_type(ov_t, eval_scope);
        if (!st_ov) st_ov = find_struct_type(ov_t, scope);
        if (st_ov) {
            tw = st_ov->total_width;
            result.struct_types[scope + "." + param_name] = *st_ov;
            result.struct_types[scope + "." + param_name].name = param_name;
            result.struct_types[param_name] = *st_ov;
            result.struct_types[param_name].name = param_name;
        } else {
            std::string cur_ps = eval_scope;
            while (!cur_ps.empty()) {
                auto it_st = result.simple_types.find(cur_ps + "." + ov_t);
                if (it_st != result.simple_types.end() && it_st->second.width > 0) {
                    tw = it_st->second.width;
                    break;
                }
                auto dot = cur_ps.rfind('.');
                cur_ps = (dot == std::string::npos) ? "" : cur_ps.substr(0, dot);
            }
            if (tw == 0) tw = resolve_type_width(ov_t);
        }
        if (tw > 0) {
            Parser::global_simple_typedefs[scope + "." + param_name] = tw;
            Parser::global_simple_typedefs[param_name] = tw;
            SimpleTypeInfo sinfo; sinfo.name = param_name; sinfo.width = tw;
            result.simple_types[scope + "." + param_name] = sinfo;
            result.simple_types[param_name] = sinfo;
            auto pv_it = result.var_dimensions.find(eval_scope + "." + ov_t);
            if (pv_it != result.var_dimensions.end()) {
                VariableDimMetadata vdm = pv_it->second;
                vdm.name = scope + "." + param_name;
                result.var_dimensions[scope + "." + param_name] = vdm;
            } else if (tw > 1) {
                VariableDimMetadata vdm;
                vdm.name = scope + "." + param_name;
                vdm.dimensions.push_back(ArrayDimInfo{(int64_t)tw - 1, 0, false, false, false});
                vdm.is_vector_or_array = true;
                result.var_dimensions[scope + "." + param_name] = vdm;
            }
        }
        result.var_to_struct_type[scope + "." + param_name] = ov_t;
        result.var_to_struct_type[param_name] = ov_t;
    };
    for (size_t i = 0; i < mod->parameters.size(); ++i) {
        const auto& p = mod->parameters[i];
        uint64_t val = 0;
        LogicVal lval;
        bool overridden = false;

        // 0. Top-level parameter overrides (if this is top module)
        if (parent_scope.empty()) {
            auto top_it = top_param_overrides.find(p.name);
            if (top_it == top_param_overrides.end()) {
                top_it = top_param_overrides.find(mod->name + "." + p.name);
            }
            if (top_it == top_param_overrides.end() && !scope.empty()) {
                top_it = top_param_overrides.find(scope + "." + p.name);
            }
            if (top_it != top_param_overrides.end()) {
                lval = top_it->second;
                val = lval.aval;
                overridden = true;
            }
        }

        // 1. Check defparam overrides FIRST (defparam takes precedence over instantiation defaults/bindings)
        if (!overridden) {
            auto dp_inst_it = defparam_overrides.find(scope);
            if (dp_inst_it != defparam_overrides.end()) {
                auto dp_it = dp_inst_it->second.find(p.name);
                if (dp_it != dp_inst_it->second.end()) {
                    val = dp_it->second;
                    if (defparam_val_overrides.count(scope) && defparam_val_overrides.at(scope).count(p.name)) {
                        lval = defparam_val_overrides.at(scope).at(p.name);
                    } else {
                        lval = LogicVal::make_known(32, val);
                    }
                    overridden = true;
                }
            }
        }

        // 2. Check instantiation-site #() overrides if not overridden by defparam
        if (!overridden && overrides && !p.is_localparam) {
            for (size_t oi = 0; oi < overrides->size(); ++oi) {
                const auto& ov = (*overrides)[oi];
                if (!ov.param_name.empty() && ov.param_name == p.name) {
                    if (p.type_name == "type") {
                        if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                            bind_type_param(ov_id->name, parent_scope, p.name);
                        }
                        lval = LogicVal::make_known(32, 0);
                        val = 0;
                    } else {
                        lval = eval_const_logic_val(ov.expr.get(), parent_scope, p.type_name);
                        val = lval.aval;
                    }
                    if (ov.expr) {
                        if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                            std::string parent_key = parent_scope.empty() ? ov_id->name : (parent_scope + "." + ov_id->name);
                            if (result.param_val_map.count(parent_key)) {
                                lval = result.param_val_map.at(parent_key);
                                val = lval.aval;
                            }
                            if (result.var_to_struct_type.count(parent_key)) {
                                result.var_to_struct_type[scope + "." + p.name] = result.var_to_struct_type.at(parent_key);
                            }
                        }
                    }
                    overridden = true;
                    break;
                } else if (ov.param_name.empty() && oi == non_local_param_idx) {
                    if (p.type_name == "type") {
                        if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                            bind_type_param(ov_id->name, parent_scope, p.name);
                        }
                        lval = LogicVal::make_known(32, 0);
                        val = 0;
                    } else {
                        lval = eval_const_logic_val(ov.expr.get(), parent_scope, p.type_name);
                        val = lval.aval;
                    }
                    if (ov.expr) {
                        if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                            std::string parent_key = parent_scope.empty() ? ov_id->name : (parent_scope + "." + ov_id->name);
                            if (result.param_val_map.count(parent_key)) {
                                lval = result.param_val_map.at(parent_key);
                                val = lval.aval;
                            }
                            if (result.var_to_struct_type.count(parent_key)) {
                                result.var_to_struct_type[scope + "." + p.name] = result.var_to_struct_type.at(parent_key);
                            }
                        }
                    }
                    overridden = true;
                    break;
                }
            }
        }

        if (overridden) {
            if (p.type_name == "type") overridden_type_params.insert(p.name);
            if (debug_out) *debug_out << "     * Parameter override: " << p.name << " = " << (lval.is_string ? lval.str_val : std::to_string(val)) << "\n";
        } else {
            if (!p.is_localparam && p.default_expr) {
                std::function<void(ExpressionNode*)> check_no_specparam = [&](ExpressionNode* e) {
                    if (!e) return;
                    if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                        if (mod->specparam_names.count(id->name)) {
                            throw std::runtime_error("A specparam shall not be used in a parameter value assignment per IEEE 1800-2023 6.20.5");
                        }
                    } else if (auto bin = dynamic_cast<BinaryOpNode*>(e)) {
                        check_no_specparam(bin->lhs.get());
                        check_no_specparam(bin->rhs.get());
                    } else if (auto un = dynamic_cast<UnaryOpNode*>(e)) {
                        check_no_specparam(un->operand.get());
                    }
                };
                check_no_specparam(p.default_expr.get());
            }
            if (p.type_name == "type" && p.default_expr) {
                if (auto def_id = dynamic_cast<IdentifierNode*>(p.default_expr.get())) {
                    std::string def_t = def_id->name;
                    auto lb = def_t.find('[');
                    auto rb = def_t.rfind(']');
                    if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
                        std::string base_t = def_t.substr(0, lb);
                        while (!base_t.empty() && isspace(base_t.front())) base_t.erase(base_t.begin());
                        while (!base_t.empty() && isspace(base_t.back())) base_t.pop_back();
                        std::string range_s = def_t.substr(lb + 1, rb - lb - 1);
                        auto col = range_s.find(':');
                        if (col != std::string::npos) {
                            std::string msb_s = range_s.substr(0, col);
                            std::string lsb_s = range_s.substr(col + 1);
                            while (!msb_s.empty() && isspace(msb_s.front())) msb_s.erase(msb_s.begin());
                            while (!msb_s.empty() && isspace(msb_s.back())) msb_s.pop_back();
                            while (!lsb_s.empty() && isspace(lsb_s.front())) lsb_s.erase(lsb_s.begin());
                            while (!lsb_s.empty() && isspace(lsb_s.back())) lsb_s.pop_back();
                            uint32_t w = 1;
                            int64_t m_v = 0, l_v = 0;
                            try {
                                Lexer msb_lex("msb", msb_s);
                                Parser msb_parser(msb_lex);
                                auto m_expr = msb_parser.parse_expression();
                                Lexer lsb_lex("lsb", lsb_s);
                                Parser lsb_parser(lsb_lex);
                                auto l_expr = lsb_parser.parse_expression();
                                m_v = (int64_t)eval_const_expr(m_expr.get(), scope);
                                l_v = (int64_t)eval_const_expr(l_expr.get(), scope);
                                w = (uint32_t)(std::abs(m_v - l_v) + 1);
                            } catch (...) {}
                            uint32_t bw = 1;
                            if (!base_t.empty() && base_t != "logic" && base_t != "bit" && base_t != "reg") {
                                const PackedStructType* st_base = find_struct_type(base_t, scope);
                                if (st_base && st_base->total_width > 0) {
                                    bw = st_base->total_width;
                                } else {
                                    uint32_t resolved = 0;
                                    std::string cur_s = scope;
                                    while (!cur_s.empty()) {
                                        auto it_st = result.simple_types.find(cur_s + "." + base_t);
                                        if (it_st != result.simple_types.end() && it_st->second.width > 0) {
                                            resolved = it_st->second.width;
                                            break;
                                        }
                                        auto dot = cur_s.rfind('.');
                                        cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                                    }
                                    if (resolved == 0) {
                                        auto it_st = result.simple_types.find(base_t);
                                        if (it_st != result.simple_types.end() && it_st->second.width > 0) resolved = it_st->second.width;
                                    }
                                    if (resolved == 0) resolved = resolve_type_width(base_t);
                                    if (resolved > 0) bw = resolved;
                                }
                            }
                            w *= bw;
                            Parser::global_simple_typedefs[scope + "." + p.name] = w;
                            Parser::global_simple_typedefs[p.name] = w;
                            SimpleTypeInfo sinfo; sinfo.name = p.name; sinfo.width = w;
                            result.simple_types[scope + "." + p.name] = sinfo;
                            result.simple_types[p.name] = sinfo;
                            VariableDimMetadata svdm;
                            svdm.name = scope + "." + p.name;
                            svdm.dimensions.push_back(ArrayDimInfo{m_v, l_v, false, false, false});
                            if (bw > 1) {
                                svdm.dimensions.push_back(ArrayDimInfo{(int64_t)bw - 1, 0, false, false, false});
                            }
                            svdm.is_vector_or_array = true;
                            result.var_dimensions[scope + "." + p.name] = svdm;
                            result.var_dimensions[p.name] = svdm;
                        }
                    } else {
                        uint32_t tw = 0;
                        const PackedStructType* st_def = find_struct_type(def_t, scope);
                        if (!st_def) st_def = find_struct_type(def_t, parent_scope);
                        if (st_def) {
                            tw = st_def->total_width;
                            result.struct_types[scope + "." + p.name] = *st_def;
                            result.struct_types[scope + "." + p.name].name = p.name;
                            result.struct_types[p.name] = *st_def;
                            result.struct_types[p.name].name = p.name;
                        } else tw = resolve_type_width(def_t);
                        if (tw > 0) {
                            Parser::global_simple_typedefs[scope + "." + p.name] = tw;
                            Parser::global_simple_typedefs[p.name] = tw;
                            SimpleTypeInfo sinfo; sinfo.name = p.name; sinfo.width = tw;
                            result.simple_types[scope + "." + p.name] = sinfo;
                            result.simple_types[p.name] = sinfo;
                        }
                    }
                }
                lval = LogicVal::make_known(32, 0);
                val = 0;
            } else {
                lval = eval_const_logic_val(p.default_expr.get(), scope, p.type_name);
                val = lval.aval;
            }
            if (debug_out) *debug_out << "     * Parameter default: " << p.name << " = " << (lval.is_string ? lval.str_val : std::to_string(val)) << "\n";
        }
        if (p.has_range && p.msb_expr) {
            int64_t msb = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
            int64_t lsb = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), scope) : 0;
            uint32_t width = (uint32_t)(std::abs(msb - lsb) + 1);
            if (!lval.is_unpacked) {
                lval = LogicOps::cast_width(lval, width, p.is_signed);
                val = lval.aval;
            } else {
                for (auto& elem : lval.unpacked_elements) {
                    elem = LogicOps::cast_width(elem, width, p.is_signed);
                }
            }
        }
        if (!p.has_range && !p.type_name.empty() && p.type_name != "signed" && p.type_name != "unsigned") {
            const PackedStructType* st = find_struct_type(p.type_name, scope);
            if (st) {
                if (lval.width < st->total_width) {
                    lval = LogicOps::cast_width(lval, st->total_width, false);
                }
                result.var_to_struct_type[scope + "." + p.name] = st->name;
            } else if (const VariableDimMetadata* vdm = Parser::find_type_dim_metadata(p.type_name)) {
                result.var_dimensions[scope + "." + p.name] = *vdm;
            }
        }
        if (p.has_range) {
            lval.is_signed = p.is_signed;
        } else if (p.is_signed) {
            lval.is_signed = true;
        }
        if (p.type_name == "bit" || p.type_name == "byte" || p.type_name == "shortint" ||
            p.type_name == "int" || p.type_name == "longint") {
            lval.coerce_to_2state();
            val = lval.aval;
        } else if (p.type_name == "real" || p.type_name == "shortreal" || lval.is_real) {
            lval = LogicVal::make_real(lval.to_real());
        }
        bool has_local_sig = false;
        for (const auto& s : mod->signals) {
            if (s.name == p.name) { has_local_sig = true; break; }
        }
        if (has_local_sig) {
            if (!p.is_localparam) ++non_local_param_idx;
            continue;
        }
        lval.is_unbased = false;
        lval.is_unbased = false;
        result.param_map[scope + "." + p.name] = val;
        result.param_val_map[scope + "." + p.name] = lval;
        {
            const PackedStructType* st_param = nullptr;
            std::string p_st_name = "";
            if (result.var_to_struct_type.count(scope + "." + p.name)) {
                p_st_name = result.var_to_struct_type.at(scope + "." + p.name);
                st_param = find_struct_type(p_st_name, scope);
            } else if (!p.type_name.empty()) {
                st_param = find_struct_type(p.type_name, scope);
            }
            if (st_param) {
                std::function<void(const PackedStructType*, const std::string&, const LogicVal&, int)> unpack_param_members =
                    [&](const PackedStructType* cur_st, const std::string& prefix, const LogicVal& cur_val, int depth) {
                        if (!cur_st || depth > 4) return;
                        for (const auto& sm : cur_st->members) {
                            LogicVal sm_val = cur_val.extract_slice(sm.offset, sm.width);
                            std::string mkey = prefix + "." + sm.name;
                            result.param_val_map[mkey] = sm_val;
                            result.param_map[mkey] = sm_val.aval;
                            if (!sm.type_name.empty()) {
                                result.var_to_struct_type[mkey] = sm.type_name;
                                if (const PackedStructType* sub_st = find_struct_type(sm.type_name, scope)) {
                                    unpack_param_members(sub_st, mkey, sm_val, depth + 1);
                                }
                            }
                        }
                    };
                unpack_param_members(st_param, scope + "." + p.name, lval, 0);
            }
        }
        bool is_unb = false;
        if (auto unb_id = dynamic_cast<IdentifierNode*>(p.default_expr.get())) {
            if (unb_id->name == "$" || unb_id->name == "__CAS_QUEUE_DOLLAR__") {
                is_unb = true;
            }
        }
        if (overridden && overrides && !p.is_localparam) {
            for (size_t oi = 0; oi < overrides->size(); ++oi) {
                const auto& ov = (*overrides)[oi];
                if ((!ov.param_name.empty() && ov.param_name == p.name) || (ov.param_name.empty() && oi == non_local_param_idx)) {
                    if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                        if (ov_id->name == "$" || ov_id->name == "__CAS_QUEUE_DOLLAR__") {
                            is_unb = true;
                        } else {
                            is_unb = false;
                        }
                    }
                    break;
                }
            }
        }
        if (is_unb) {
            result.unbounded_params.insert(scope + "." + p.name);
            if (parent_scope.empty()) {
                result.unbounded_params.insert(p.name);
            }
        }
        if (parent_scope.empty()) {
            result.param_map[p.name] = val;
            result.param_val_map[p.name] = lval;
        }
        if (!p.type_name.empty()) {
            result.var_to_struct_type[scope + "." + p.name] = p.type_name;
            result.var_to_struct_type[p.name] = p.type_name;
        }
        VariableDimMetadata pvdm;
        pvdm.name = scope + "." + p.name;
        if (!p.unpacked_dimensions.empty()) {
            for (const auto& udim : p.unpacked_dimensions) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(udim.left_expr.get(), scope));
                int64_t b2 = udim.right_expr ? eval_const_signed_val(eval_const_expr(udim.right_expr.get(), scope)) : 0;
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = true;
                pvdm.dimensions.push_back(info);
            }
            pvdm.unpacked_dims = (uint32_t)pvdm.dimensions.size();
            pvdm.is_vector_or_array = true;
        }
        if (p.has_range && p.msb_expr) {
            int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
            int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), scope) : 0;
            pvdm.dimensions.push_back({b1, b2, false, false, false});
            pvdm.is_vector_or_array = true;
        }
        if (pvdm.is_vector_or_array) {
            result.var_dimensions[scope + "." + p.name] = pvdm;
            if (parent_scope.empty()) {
                result.var_dimensions[p.name] = pvdm;
            }
        }
        if (overridden && overrides && !p.is_localparam) {
            for (size_t oi = 0; oi < overrides->size(); ++oi) {
                const auto& ov = (*overrides)[oi];
                if ((!ov.param_name.empty() && ov.param_name == p.name) || (ov.param_name.empty() && oi == non_local_param_idx)) {
                    if (auto ov_id = dynamic_cast<IdentifierNode*>(ov.expr.get())) {
                        std::string cur_ps = parent_scope;
                        std::string found_type;
                        while (true) {
                            std::string ov_scoped = cur_ps.empty() ? ov_id->name : (cur_ps + "." + ov_id->name);
                            if (result.var_to_struct_type.count(ov_scoped)) {
                                found_type = result.var_to_struct_type.at(ov_scoped);
                                break;
                            }
                            if (cur_ps.empty()) break;
                            auto dot = cur_ps.rfind('.');
                            if (dot == std::string::npos) cur_ps.clear();
                            else cur_ps = cur_ps.substr(0, dot);
                        }
                        if (found_type.empty() && result.var_to_struct_type.count(ov_id->name)) {
                            found_type = result.var_to_struct_type.at(ov_id->name);
                        }
                        if (!found_type.empty()) {
                            result.var_to_struct_type[scope + "." + p.name] = found_type;
                            result.var_to_struct_type[p.name] = found_type;
                        }
                    }
                    break;
                }
            }
        }
        if (!p.is_localparam) ++non_local_param_idx;
    }

    // Re-evaluate module struct typedefs after parameters are resolved so parameterized struct member widths (e.g. CVA6Cfg.VLEN) are fully accurate
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& pair : mod->struct_typedefs) {
            const std::string& st_name = pair.first;
            const auto& st_node = pair.second;
            if (!st_node) continue;
            if (overridden_type_params.count(st_name)) continue;

            PackedStructType st;
            st.name = st_name;
            st.is_signed = st_node->is_signed;
            st.is_union = st_node->is_union;
            st.is_tagged = st_node->is_tagged;
            st.tag_bits = st_node->tag_bits;
            st.payload_width = st_node->payload_width;

            size_t n = st_node->members.size();
            std::vector<uint32_t> member_widths(n, 1);
            std::vector<uint32_t> member_elem_widths(n, 1);
            std::vector<int64_t> member_msbs(n, 0);
            std::vector<int64_t> member_lsbs(n, 0);
            std::vector<int64_t> member_outer_lows(n, 0);
            for (size_t i = 0; i < n; ++i) {
                const auto& mn = st_node->members[i];
                uint32_t mw = mn.width;
                uint32_t ew = mn.elem_width;
                int64_t m_msb = mn.msb;
                int64_t m_lsb = mn.lsb;
                int64_t m_olow = mn.outer_low;
                uint32_t base_tw = 1;
                if (!mn.type_name.empty() && mn.type_name != "logic" && mn.type_name != "bit" && mn.type_name != "reg") {
                    const PackedStructType* inner_st = find_struct_type(mn.type_name, scope);
                    if (inner_st && inner_st->total_width > 0) {
                        base_tw = inner_st->total_width;
                    } else {
                        uint32_t tw = 0;
                        std::string cur_s = scope;
                        while (!cur_s.empty()) {
                            std::string scoped = cur_s + "." + mn.type_name;
                            auto it_sim = result.simple_types.find(scoped);
                            if (it_sim != result.simple_types.end() && it_sim->second.width > 0) {
                                tw = it_sim->second.width;
                                break;
                            }
                            auto it_enum = result.enum_types.find(scoped);
                            if (it_enum != result.enum_types.end() && it_enum->second.width > 0) {
                                tw = it_enum->second.width;
                                break;
                            }
                            auto dot = cur_s.rfind('.');
                            cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                        }
                        if (tw == 0) tw = resolve_type_width(mn.type_name);
                        if (tw > 0) base_tw = tw;
                    }
                }
                if (!mn.packed_dimensions.empty()) {
                    try {
                        uint64_t total_mult = 1;
                        uint64_t inner_mult = 1;
                        for (size_t d = 0; d < mn.packed_dimensions.size(); ++d) {
                            int64_t dm = eval_const_signed_val(eval_const_expr(mn.packed_dimensions[d].first.get(), scope));
                            int64_t dl = mn.packed_dimensions[d].second ? eval_const_signed_val(eval_const_expr(mn.packed_dimensions[d].second.get(), scope)) : 0;
                            uint64_t dsz = (uint64_t)(std::abs(dm - dl) + 1);
                            total_mult *= dsz;
                            if (d == 0) {
                                m_msb = dm;
                                m_lsb = dl;
                                m_olow = std::min(dm, dl);
                            } else {
                                inner_mult *= dsz;
                            }
                        }
                        if (total_mult > 0 && total_mult <= 65536) {
                            mw = (uint32_t)(total_mult * base_tw);
                            ew = (mn.packed_dimensions.size() > 1 || base_tw > 1) ? (uint32_t)(inner_mult * base_tw) : 1;
                        }
                    } catch (...) {}
                } else if (mn.msb_expr) {
                    try {
                        int64_t m = eval_const_signed_val(eval_const_expr(mn.msb_expr.get(), scope));
                        int64_t l = mn.lsb_expr ? eval_const_signed_val(eval_const_expr(mn.lsb_expr.get(), scope)) : 0;
                        if (m >= 0 && l >= 0 && std::abs(m - l) < 65536) {
                            uint32_t dim_sz = (uint32_t)(std::abs(m - l) + 1);
                            mw = dim_sz;
                            m_msb = m;
                            m_lsb = l;
                            m_olow = std::min(m, l);
                            if (mn.elem_width > 1) { mw *= mn.elem_width; ew = mn.elem_width; }
                            else if (base_tw > 1) { mw *= base_tw; ew = base_tw; }
                            else if (mn.width > mw && mn.width % mw == 0) { ew = mn.width / dim_sz; mw = mn.width; }
                        }
                    } catch (...) {}
                } else if (!mn.type_name.empty()) {
                    mw = base_tw;
                }
                if (mw > 65536) mw = 1;
                member_widths[i] = mw;
                member_elem_widths[i] = ew;
                member_msbs[i] = m_msb;
                member_lsbs[i] = m_lsb;
                member_outer_lows[i] = m_olow;
            }

            std::vector<uint32_t> offsets(n, 0);
            uint32_t running_offset = 0;
            if (st.is_union) {
                for (size_t i = 0; i < n; ++i) offsets[i] = 0;
                uint32_t max_w = 0;
                for (uint32_t mw : member_widths) if (mw > max_w) max_w = mw;
                st.payload_width = max_w;
                st.total_width = st.is_tagged ? (st.tag_bits + max_w) : max_w;
            } else {
                for (int i = (int)n - 1; i >= 0; --i) {
                    offsets[i] = running_offset;
                    running_offset += member_widths[i];
                }
                st.total_width = running_offset;
            }

            for (size_t i = 0; i < n; ++i) {
                const auto& mn = st_node->members[i];
                StructMember sm;
                sm.name = mn.name;
                sm.width = member_widths[i];
                sm.offset = offsets[i];
                sm.is_signed = mn.is_signed;
                sm.type_name = mn.type_name;
                sm.msb = member_msbs[i];
                sm.lsb = member_lsbs[i];
                sm.elem_width = member_elem_widths[i];
                sm.outer_low = member_outer_lows[i];
                sm.default_expr = mn.default_value;
                st.members.push_back(sm);
            }
            result.struct_types[st_name] = st;
            result.struct_types[scope + "." + st_name] = st;

            if (st.total_width > 0) {
                VariableDimMetadata svdm;
                svdm.name = scope + "." + st_name;
                svdm.dimensions.push_back(ArrayDimInfo{(int64_t)st.total_width - 1, 0, false});
                svdm.is_vector_or_array = true;
                result.var_dimensions[scope + "." + st_name] = svdm;
                result.var_dimensions[st_name] = svdm;
                Parser::global_type_dimensions[scope + "." + st_name] = svdm;
                Parser::global_type_dimensions[st_name] = svdm;
                Parser::global_simple_typedefs[scope + "." + st_name] = st.total_width;
                Parser::global_simple_typedefs[st_name] = st.total_width;
                SimpleTypeInfo sinfo;
                sinfo.name = st_name;
                sinfo.width = st.total_width;
                result.simple_types[scope + "." + st_name] = sinfo;
                result.simple_types[st_name] = sinfo;
            }
        }
    }

    // Re-evaluate localparams after module struct_typedefs are elaborated so $bits(local_struct_t)
    // reflects overridden type/value parameters in this instance.
    for (const auto& p : mod->parameters) {
        if (!p.is_localparam || p.type_name == "type" || !p.default_expr) continue;
        bool has_local_sig = false;
        for (const auto& s : mod->signals) {
            if (s.name == p.name) { has_local_sig = true; break; }
        }
        if (has_local_sig) continue;
        LogicVal lval = eval_const_logic_val(p.default_expr.get(), scope, p.type_name);
        uint64_t val = lval.aval;
        if (p.has_range && p.msb_expr) {
            try {
                int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
                int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), scope) : 0;
                uint32_t target_w = (uint32_t)(std::abs(b1 - b2) + 1);
                if (target_w > 0 && target_w != lval.width) {
                    lval = LogicOps::cast_width(lval, target_w, p.is_signed);
                    val = lval.aval;
                }
            } catch (...) {}
        }
        if (p.has_range) {
            lval.is_signed = p.is_signed;
        } else if (p.is_signed) {
            lval.is_signed = true;
        }
        if (p.type_name == "bit" || p.type_name == "byte" || p.type_name == "shortint" ||
            p.type_name == "int" || p.type_name == "longint") {
            lval.coerce_to_2state();
            val = lval.aval;
        } else if (p.type_name == "real" || p.type_name == "shortreal" || lval.is_real) {
            lval = LogicVal::make_real(lval.to_real());
        }
        lval.is_unbased = false;
        lval.is_unbased = false;
        result.param_map[scope + "." + p.name] = val;
        result.param_val_map[scope + "." + p.name] = lval;
        if (parent_scope.empty()) {
            result.param_map[p.name] = val;
            result.param_val_map[p.name] = lval;
        }
    }

    for (const auto& p : mod->parameters) {
        if (p.type_name == "type") {
            if (result.simple_types.count(scope + "." + p.name) ||
                result.struct_types.count(scope + "." + p.name) ||
                result.enum_types.count(scope + "." + p.name)) {
                continue;
            }
            const PackedStructType* st = find_struct_type(p.name, scope);
            if (st && st->total_width > 0) {
                result.struct_types[scope + "." + p.name] = *st;
                result.struct_types[scope + "." + p.name].name = p.name;
                result.struct_types[p.name] = *st;
                result.struct_types[p.name].name = p.name;
                Parser::global_simple_typedefs[scope + "." + p.name] = st->total_width;
                Parser::global_simple_typedefs[p.name] = st->total_width;
                SimpleTypeInfo sinfo;
                sinfo.name = p.name;
                sinfo.width = st->total_width;
                result.simple_types[scope + "." + p.name] = sinfo;
                result.simple_types[p.name] = sinfo;
            }
        }
    }

    for (const auto& td : mod->typedefs) {
        if (!td) continue;
        if (!td->packed_dims.empty() || !td->unpacked_dims.empty()) {
            uint32_t pw = 1;
            std::vector<ArrayDimInfo> sdims;
            for (const auto& udim : td->unpacked_dims) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(udim.left_expr.get(), scope));
                int64_t b2 = udim.right_expr ? eval_const_signed_val(eval_const_expr(udim.right_expr.get(), scope)) : 0;
                if (udim.is_single) {
                    b2 = b1 > 0 ? (b1 - 1) : 0;
                    b1 = 0;
                }
                sdims.push_back({b1, b2, true, false, false});
            }
            for (const auto& pdim : td->packed_dims) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(pdim.left_expr.get(), scope));
                int64_t b2 = pdim.right_expr ? eval_const_signed_val(eval_const_expr(pdim.right_expr.get(), scope)) : 0;
                pw *= (uint32_t)(std::abs(b1 - b2) + 1);
                sdims.push_back({b1, b2, false, false, false});
            }
            uint32_t bw = get_type_width(td->base_type, scope);
            if (bw > 0) {
                pw *= bw;
            }
            const VariableDimMetadata* base_vdm = nullptr;
            std::string cur_bs = scope;
            while (!cur_bs.empty()) {
                auto b_it = result.var_dimensions.find(cur_bs + "." + td->base_type);
                if (b_it != result.var_dimensions.end()) {
                    base_vdm = &b_it->second;
                    break;
                }
                auto dot = cur_bs.rfind('.');
                cur_bs = (dot == std::string::npos) ? "" : cur_bs.substr(0, dot);
            }
            if (!base_vdm) {
                base_vdm = Parser::find_type_dim_metadata(td->base_type);
            }
            if (!base_vdm) {
                auto b_it = result.var_dimensions.find(td->base_type);
                if (b_it != result.var_dimensions.end()) base_vdm = &b_it->second;
            }
            uint64_t base_vdm_w = 1;
            if (base_vdm) {
                for (const auto& d : base_vdm->dimensions) {
                    if (!d.is_unpacked) base_vdm_w *= (uint64_t)d.size();
                }
            }
            if (base_vdm && base_vdm_w == bw) {
                for (const auto& d : base_vdm->dimensions) {
                    if (!d.is_unpacked) sdims.push_back(d);
                }
            } else if (bw > 1) {
                sdims.push_back(ArrayDimInfo{(int64_t)bw - 1, 0, false, false, false});
            }
            if (pw == 0) pw = 1;
            SimpleTypeInfo sinfo;
            sinfo.name = td->type_name;
            sinfo.base_type = td->base_type;
            sinfo.width = pw;
            sinfo.is_signed = td->is_signed;
            result.simple_types[scope + "." + td->type_name] = sinfo;
            result.simple_types[td->type_name] = sinfo;

            VariableDimMetadata svdm;
            svdm.name = scope + "." + td->type_name;
            svdm.dimensions = sdims;
            svdm.unpacked_dims = (uint32_t)td->unpacked_dims.size();
            svdm.is_vector_or_array = true;
            result.var_dimensions[scope + "." + td->type_name] = svdm;
            result.var_dimensions[td->type_name] = svdm;

            std::string st_name = td->base_type;
            if (result.var_to_struct_type.count(scope + "." + td->base_type)) {
                st_name = result.var_to_struct_type.at(scope + "." + td->base_type);
            } else if (result.var_to_struct_type.count(td->base_type)) {
                st_name = result.var_to_struct_type.at(td->base_type);
            }
            if (find_struct_type(st_name, scope)) {
                result.var_to_struct_type[scope + "." + td->type_name] = st_name;
                result.var_to_struct_type[td->type_name] = st_name;
            }
        }
    }

    // Re-evaluate module struct typedefs after local typedefs (e.g. hpdcache_mem_addr_t) are resolved
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& pair : mod->struct_typedefs) {
            const std::string& st_name = pair.first;
            const auto& st_node = pair.second;
            if (!st_node) continue;
            if (overridden_type_params.count(st_name)) continue;

            PackedStructType st;
            st.name = st_name;
            st.is_signed = st_node->is_signed;
            st.is_union = st_node->is_union;
            st.is_tagged = st_node->is_tagged;
            st.tag_bits = st_node->tag_bits;
            st.payload_width = st_node->payload_width;

            size_t n = st_node->members.size();
            std::vector<uint32_t> member_widths(n, 1);
            std::vector<uint32_t> member_elem_widths(n, 1);
            std::vector<int64_t> member_msbs(n, 0);
            std::vector<int64_t> member_lsbs(n, 0);
            std::vector<int64_t> member_outer_lows(n, 0);
            for (size_t i = 0; i < n; ++i) {
                const auto& mn = st_node->members[i];
                uint32_t mw = mn.width;
                uint32_t ew = mn.elem_width;
                int64_t m_msb = mn.msb;
                int64_t m_lsb = mn.lsb;
                int64_t m_olow = mn.outer_low;
                uint32_t base_tw = 1;
                if (!mn.type_name.empty() && mn.type_name != "logic" && mn.type_name != "bit" && mn.type_name != "reg") {
                    uint32_t tw = get_type_width(mn.type_name, scope);
                    if (tw > 0) base_tw = tw;
                }
                if (!mn.packed_dimensions.empty()) {
                    try {
                        uint64_t total_mult = 1;
                        uint64_t inner_mult = 1;
                        for (size_t d = 0; d < mn.packed_dimensions.size(); ++d) {
                            int64_t dm = eval_const_signed_val(eval_const_expr(mn.packed_dimensions[d].first.get(), scope));
                            int64_t dl = mn.packed_dimensions[d].second ? eval_const_signed_val(eval_const_expr(mn.packed_dimensions[d].second.get(), scope)) : 0;
                            uint64_t dsz = (uint64_t)(std::abs(dm - dl) + 1);
                            total_mult *= dsz;
                            if (d == 0) {
                                m_msb = dm;
                                m_lsb = dl;
                                m_olow = std::min(dm, dl);
                            } else {
                                inner_mult *= dsz;
                            }
                        }
                        if (total_mult > 0 && total_mult <= 65536) {
                            mw = (uint32_t)(total_mult * base_tw);
                            ew = (mn.packed_dimensions.size() > 1 || base_tw > 1) ? (uint32_t)(inner_mult * base_tw) : 1;
                        }
                    } catch (...) {}
                } else if (mn.msb_expr) {
                    try {
                        int64_t m = eval_const_signed_val(eval_const_expr(mn.msb_expr.get(), scope));
                        int64_t l = mn.lsb_expr ? eval_const_signed_val(eval_const_expr(mn.lsb_expr.get(), scope)) : 0;
                        if (m >= 0 && l >= 0 && std::abs(m - l) < 65536) {
                            uint32_t dim_sz = (uint32_t)(std::abs(m - l) + 1);
                            mw = dim_sz;
                            m_msb = m;
                            m_lsb = l;
                            m_olow = std::min(m, l);
                            if (mn.elem_width > 1) { mw *= mn.elem_width; ew = mn.elem_width; }
                            else if (base_tw > 1) { mw *= base_tw; ew = base_tw; }
                            else if (mn.width > mw && mn.width % mw == 0) { ew = mn.width / dim_sz; mw = mn.width; }
                        }
                    } catch (...) {}
                } else if (!mn.type_name.empty()) {
                    mw = base_tw;
                }
                if (mw > 65536) mw = 1;
                member_widths[i] = mw;
                member_elem_widths[i] = ew;
                member_msbs[i] = m_msb;
                member_lsbs[i] = m_lsb;
                member_outer_lows[i] = m_olow;
            }

            std::vector<uint32_t> offsets(n, 0);
            uint32_t running_offset = 0;
            if (st.is_union) {
                for (size_t i = 0; i < n; ++i) offsets[i] = 0;
                uint32_t max_w = 0;
                for (uint32_t mw : member_widths) if (mw > max_w) max_w = mw;
                st.payload_width = max_w;
                st.total_width = st.is_tagged ? (st.tag_bits + max_w) : max_w;
            } else {
                for (int i = (int)n - 1; i >= 0; --i) {
                    offsets[i] = running_offset;
                    running_offset += member_widths[i];
                }
                st.total_width = running_offset;
            }

            for (size_t i = 0; i < n; ++i) {
                const auto& mn = st_node->members[i];
                StructMember sm;
                sm.name = mn.name;
                sm.width = member_widths[i];
                sm.offset = offsets[i];
                sm.is_signed = mn.is_signed;
                sm.type_name = mn.type_name;
                sm.msb = member_msbs[i];
                sm.lsb = member_lsbs[i];
                sm.elem_width = member_elem_widths[i];
                sm.outer_low = member_outer_lows[i];
                sm.default_expr = mn.default_value;
                st.members.push_back(sm);
            }
            result.struct_types[st_name] = st;
            result.struct_types[scope + "." + st_name] = st;

            if (st.total_width > 0) {
                VariableDimMetadata svdm;
                svdm.name = scope + "." + st_name;
                svdm.dimensions.push_back(ArrayDimInfo{(int64_t)st.total_width - 1, 0, false});
                svdm.is_vector_or_array = true;
                result.var_dimensions[scope + "." + st_name] = svdm;
                result.var_dimensions[st_name] = svdm;
                Parser::global_type_dimensions[scope + "." + st_name] = svdm;
                Parser::global_type_dimensions[st_name] = svdm;
                Parser::global_simple_typedefs[scope + "." + st_name] = st.total_width;
                Parser::global_simple_typedefs[st_name] = st.total_width;
                SimpleTypeInfo sinfo;
                sinfo.name = st_name;
                sinfo.width = st.total_width;
                result.simple_types[scope + "." + st_name] = sinfo;
                result.simple_types[st_name] = sinfo;
            }
        }
    }
}
