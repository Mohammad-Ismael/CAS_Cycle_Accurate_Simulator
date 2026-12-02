#include "elaborator_internal.hpp"

void Elaborator::elaborate_module(ModuleNode* mod, const std::string& scope,
                                 const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                 const std::vector<ParamOverride>* overrides,
                                 const std::string& parent_scope,
                                 std::ostream* debug_out) {
    ModuleNode* prev_module = current_module;
    current_module = mod;
    result.scope_cu_id[scope] = mod->compilation_unit_id;
    if (debug_out) {
        *debug_out << "[ELAB] " << mod->name << " [" << scope << "]\n";
        *debug_out << "  -> Scoping module '" << mod->name << "' as [" << scope << "]\n";
    }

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

    auto get_type_width = [&](const std::string& tname, const std::string& sc) -> uint32_t {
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
    };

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

    for (auto& p : mod->ports) {
        uint32_t elem_w = 1;
        if (!p.type_name.empty()) {
            uint32_t tw = get_type_width(p.type_name, scope);
            if (tw > 0) elem_w = tw;
            if (!p.is_signed) {
                std::string bare = p.type_name;
                auto colon = p.type_name.find("::");
                if (colon != std::string::npos) bare = p.type_name.substr(colon + 2);
                if (Parser::global_enum_typedefs.count(bare) && Parser::global_enum_typedefs.at(bare)->is_signed) {
                    p.is_signed = true;
                }
            }
        }
        uint32_t w = elem_w;
        bool has_explicit_packed = false;
        if (!p.packed_dimensions.empty()) {
            has_explicit_packed = true;
            uint32_t packed_mult = 1;
            for (const auto& pdim : p.packed_dimensions) {
                int64_t b1 = (int64_t)eval_const_expr(pdim.left_expr.get(), scope);
                int64_t b2 = pdim.right_expr ? (int64_t)eval_const_expr(pdim.right_expr.get(), scope) : 0;
                packed_mult *= (uint32_t)(std::abs(b1 - b2) + 1);
            }
            w = elem_w * packed_mult;
        } else if (p.msb_expr && p.lsb_expr) {
            if (elem_w > 1) {
                w = elem_w;
            } else {
                has_explicit_packed = true;
                int64_t msb = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
                int64_t lsb = (int64_t)eval_const_expr(p.lsb_expr.get(), scope);
                w = (uint32_t)(std::abs(msb - lsb) + 1);
            }
        }

        const VariableDimMetadata* type_meta = nullptr;
        bool has_scoped_vdm = false;
        auto scoped_vdm_it = result.var_dimensions.find(scope + "." + p.type_name);
        if (!p.type_name.empty() && scoped_vdm_it != result.var_dimensions.end()) {
            type_meta = &scoped_vdm_it->second;
            has_scoped_vdm = true;
        } else if (!p.type_name.empty() &&
                   !find_struct_type(p.type_name, scope) &&
                   result.simple_types.find(scope + "." + p.type_name) == result.simple_types.end() &&
                   result.var_to_struct_type.find(scope + "." + p.type_name) == result.var_to_struct_type.end()) {
            type_meta = Parser::find_type_dim_metadata(p.type_name);
        }
        if (type_meta && !has_explicit_packed && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0 && (has_scoped_vdm || elem_w <= 1)) {
            uint32_t pw = 1;
            for (const auto& d : type_meta->dimensions) {
                pw *= (uint32_t)d.size();
            }
            if (pw > 0) w = pw;
        }
        if (p.is_array) {
            std::vector<ArrayDimInfo> all_dims;
            uint32_t total_depth = 1;
            if (!p.unpacked_dimensions.empty()) {
                for (const auto& udim : p.unpacked_dimensions) {
                    int64_t b1 = eval_const_signed_val(eval_const_expr(udim.left_expr.get(), scope));
                    int64_t b2 = udim.right_expr ? eval_const_signed_val(eval_const_expr(udim.right_expr.get(), scope)) : 0;
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    all_dims.push_back(info);
                    total_depth *= (uint32_t)info.size();
                }
            } else {
                int64_t b1 = 0;
                int64_t b2 = 0;
                if (p.bound1_expr && p.bound2_expr) {
                    b1 = eval_const_signed_val(eval_const_expr(p.bound1_expr.get(), scope));
                    b2 = eval_const_signed_val(eval_const_expr(p.bound2_expr.get(), scope));
                } else if (p.bound1_expr) {
                    uint32_t d = (uint32_t)eval_const_expr(p.bound1_expr.get(), scope);
                    b1 = 0;
                    b2 = d > 0 ? (int64_t)(d - 1) : 0;
                }
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = true;
                all_dims.push_back(info);
                total_depth = (uint32_t)info.size();
            }
            uint32_t unpacked_cnt = (uint32_t)all_dims.size();

            // Packed dimensions
            if (!p.packed_dimensions.empty()) {
                for (const auto& pdim : p.packed_dimensions) {
                    int64_t b1 = (int64_t)eval_const_expr(pdim.left_expr.get(), scope);
                    int64_t b2 = pdim.right_expr ? (int64_t)eval_const_expr(pdim.right_expr.get(), scope) : 0;
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = false;
                    all_dims.push_back(info);
                }
            } else if (p.msb_expr) {
                int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
                int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), scope) : 0;
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = false;
                all_dims.push_back(info);
            } else if (p.type_name == "int" || p.type_name == "integer") {
                all_dims.push_back({31, 0, false, false, false});
            } else if (p.type_name == "byte") {
                all_dims.push_back({7, 0, false, false, false});
            } else if (p.type_name == "shortint") {
                all_dims.push_back({15, 0, false, false, false});
            } else if (p.type_name == "longint" || p.type_name == "time") {
                all_dims.push_back({63, 0, false, false, false});
            }

            std::string mem_scope = scope + "." + p.name;
            int64_t b1_first = all_dims.empty() ? 0 : all_dims[0].left;
            int64_t b2_first = all_dims.empty() ? 0 : all_dims[0].right;
            MemoryArray marr(mem_scope, w, total_depth, b1_first, b2_first);
            if (p.type_name == "real" || p.type_name == "shortreal") {
                marr.is_real = true;
                for (auto& wrd : marr.words) wrd = LogicVal(0.0);
            }
            marr.dimensions = all_dims;
            marr.unpacked_dims_count = unpacked_cnt;
            for (const auto& d : all_dims) {
                if (!d.is_unpacked) {
                    marr.packed_lsb = std::min(d.left, d.right);
                    break;
                }
            }
            result.memory_map[mem_scope] = marr;

            VariableDimMetadata vdm;
            vdm.name = mem_scope;
            vdm.dimensions = all_dims;
            vdm.unpacked_dims = unpacked_cnt;
            vdm.is_vector_or_array = true;
            result.var_dimensions[mem_scope] = vdm;
            result.var_dimensions[p.name] = vdm;

            if (debug_out) {
                *debug_out << "     * Port Memory allocated: " << mem_scope 
                           << " [" << w << "-bit x " << total_depth << " words]\n";
            }
            continue;
        }
        size_t pid = get_or_create_net(scope + "." + p.name, w, p.is_signed, p.net_kind);
        result.netlist[pid].is_port = true;
        if (!p.type_name.empty() && result.netlist[pid].type_name.empty()) {
            result.netlist[pid].type_name = p.type_name;
        }
        if (p.type_name == "bit" || p.type_name == "byte" ||
            p.type_name == "shortint" || p.type_name == "longint" || p.type_name == "int") {
            result.netlist[pid].type_name = p.type_name;
            result.netlist[pid].is_2state = true;
            result.netlist[pid].value = LogicVal(w, 0, 0, p.is_signed);
            result.netlist[pid].prev_value = LogicVal(w, 0, 0, p.is_signed);
        }
        if (p.type_name == "real" || p.type_name == "shortreal") {
            result.netlist[pid].type_name = p.type_name;
            result.netlist[pid].value = LogicVal::make_real(0.0);
            result.netlist[pid].prev_value = LogicVal::make_real(0.0);
        }
        if (p.is_chandle || p.type_name == "chandle") {
            result.netlist[pid].is_chandle = true;
            result.netlist[pid].type_name = "chandle";
            result.netlist[pid].value = LogicVal(64, 0, 0);
            result.netlist[pid].prev_value = LogicVal(64, 0, 0);
            result.chandle_names.insert(scope + "." + p.name);
            result.chandle_names.insert(p.name);
        }
        if (p.is_semaphore || p.type_name == "semaphore") {
            result.netlist[pid].is_semaphore = true;
            result.netlist[pid].type_name = "semaphore";
            result.netlist[pid].value = LogicVal(64, 0, 0);
            result.netlist[pid].prev_value = LogicVal(64, 0, 0);
            result.semaphore_handle_names.insert(scope + "." + p.name);
            result.semaphore_handle_names.insert(p.name);
        }
        if (p.is_mailbox || p.type_name == "mailbox") {
            result.netlist[pid].is_mailbox = true;
            result.netlist[pid].type_name = "mailbox";
            result.netlist[pid].value = LogicVal(64, 0, 0);
            result.netlist[pid].prev_value = LogicVal(64, 0, 0);
            result.mailbox_handle_names.insert(scope + "." + p.name);
            result.mailbox_handle_names.insert(p.name);
        }
        if (p.is_open_array) {
            result.open_array_names.insert(scope + "." + p.name);
            result.open_array_names.insert(p.name);
        }
        if (p.type_name == "string") {
            result.netlist[pid].type_name = "string";
            result.netlist[pid].value = LogicVal::make_string("");
            result.netlist[pid].prev_value = LogicVal::make_string("");
            result.string_net_names.insert(scope + "." + p.name);
            result.string_net_names.insert(p.name);
        }
        if (!p.type_name.empty()) {
            result.netlist[pid].type_name = p.type_name;
            result.var_to_enum_type[scope + "." + p.name] = p.type_name;
            result.var_to_enum_type[p.name] = p.type_name;
            result.var_to_struct_type[scope + "." + p.name] = p.type_name;
            result.var_to_struct_type[p.name] = p.type_name;
        }
        if (p.default_value) {
            std::function<void(ExpressionNode*)> validate_port_default = [&](ExpressionNode* e) {
                if (!e) return;
                if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                    std::string cur_scope = scope;
                    bool is_const = false;
                    while (!cur_scope.empty()) {
                        if (result.param_map.count(cur_scope + "." + id->name) ||
                            result.enum_constant_map.count(cur_scope + "." + id->name)) {
                            is_const = true;
                            break;
                        }
                        auto dot = cur_scope.rfind('.');
                        if (dot == std::string::npos) cur_scope = "";
                        else cur_scope = cur_scope.substr(0, dot);
                    }
                    if (!is_const && (result.param_map.count(id->name) || result.enum_constant_map.count(id->name))) {
                        is_const = true;
                    }
                    if (!is_const) {
                        throw std::runtime_error("A reference to a wire or reg ('" + id->name + "') is not allowed in a constant expression for port default value per IEEE 1800-2023 §23.2.2.4");
                    }
                } else if (auto bin = dynamic_cast<BinaryOpNode*>(e)) {
                    validate_port_default(bin->lhs.get());
                    validate_port_default(bin->rhs.get());
                } else if (auto un = dynamic_cast<UnaryOpNode*>(e)) {
                    validate_port_default(un->operand.get());
                } else if (auto tern = dynamic_cast<TernaryOpNode*>(e)) {
                    validate_port_default(tern->condition.get());
                    validate_port_default(tern->true_expr.get());
                    validate_port_default(tern->false_expr.get());
                } else if (auto concat = dynamic_cast<ConcatNode*>(e)) {
                    for (auto& elem : concat->elements) validate_port_default(elem.get());
                }
            };
            validate_port_default(p.default_value.get());
            uint64_t init_val = eval_const_expr(p.default_value.get(), scope);
            LogicVal iv = LogicVal(w, init_val, 0);
            result.netlist[pid].value = iv;
            result.netlist[pid].prev_value = iv;
            result.netlist[pid].modified = false;
        } else if (!p.type_name.empty()) {
            const PackedStructType* st = find_struct_type(p.type_name, scope);
            if (st) {
                bool has_def = false;
                for (const auto& mem : st->members) {
                    if (mem.default_expr || mem.has_default) { has_def = true; break; }
                }
                if (has_def) {
                    LogicVal iv(w, 0, 0);
                    for (const auto& mem : st->members) {
                        if (mem.default_expr) {
                            LogicVal mv = eval_const_logic_val(mem.default_expr.get(), scope);
                            mv = LogicOps::cast_width(mv, mem.width, mem.is_signed);
                            iv.deposit_slice(mem.offset, mem.width, mv);
                        } else if (mem.has_default) {
                            iv.deposit_slice(mem.offset, mem.width, mem.default_val);
                        }
                    }
                    result.netlist[pid].value = iv;
                    result.netlist[pid].prev_value = iv;
                    result.netlist[pid].modified = false;
                }
            }
        }

        const VariableDimMetadata* p_type_meta = nullptr;
        if (!p.type_name.empty()) {
            auto p_vdm_it = result.var_dimensions.find(scope + "." + p.type_name);
            if (p_vdm_it != result.var_dimensions.end()) {
                p_type_meta = &p_vdm_it->second;
            } else if (!find_struct_type(p.type_name, scope) &&
                       result.simple_types.find(scope + "." + p.type_name) == result.simple_types.end() &&
                       result.var_to_struct_type.find(scope + "." + p.type_name) == result.var_to_struct_type.end()) {
                p_type_meta = Parser::find_type_dim_metadata(p.type_name);
            }
        }

        VariableDimMetadata pvdm;
        pvdm.name = scope + "." + p.name;
        if (!p.packed_dimensions.empty()) {
            uint32_t p_total = 1;
            for (const auto& pdim : p.packed_dimensions) {
                int64_t b1 = (int64_t)eval_const_expr(pdim.left_expr.get(), scope);
                int64_t b2 = pdim.right_expr ? (int64_t)eval_const_expr(pdim.right_expr.get(), scope) : 0;
                pvdm.dimensions.push_back({b1, b2, false, false, false});
                p_total *= (uint32_t)(std::abs(b1 - b2) + 1);
            }
            if (elem_w > 1 && w > p_total) {
                if (p_type_meta && !p_type_meta->dimensions.empty() && p_type_meta->unpacked_dims == 0) {
                    for (const auto& td_dim : p_type_meta->dimensions) {
                        pvdm.dimensions.push_back(td_dim);
                    }
                } else {
                    pvdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
                }
            }
            pvdm.is_vector_or_array = true;
        } else if (p_type_meta && !p_type_meta->dimensions.empty() && p_type_meta->unpacked_dims == 0) {
            pvdm.dimensions = p_type_meta->dimensions;
            pvdm.unpacked_dims = 0;
            pvdm.is_vector_or_array = true;
        } else if (p.msb_expr) {
            int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), scope);
            int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), scope) : 0;
            pvdm.dimensions.push_back({b1, b2, false, false, false});
            uint32_t dim_w = (uint32_t)(std::abs(b1 - b2) + 1);
            if (elem_w > 1 && w > dim_w) {
                pvdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
            }
            pvdm.is_vector_or_array = true;
        } else if (p.type_name == "int" || p.type_name == "integer") {
            pvdm.dimensions.push_back({31, 0, false, false, false});
            pvdm.is_vector_or_array = true;
        } else if (p.type_name == "byte") {
            pvdm.dimensions.push_back({7, 0, false, false, false});
            pvdm.is_vector_or_array = true;
        } else if (p.type_name == "shortint") {
            pvdm.dimensions.push_back({15, 0, false, false, false});
            pvdm.is_vector_or_array = true;
        } else if (p.type_name == "longint" || p.type_name == "time") {
            pvdm.dimensions.push_back({63, 0, false, false, false});
            pvdm.is_vector_or_array = true;
        } else if (w > 1) {
            pvdm.dimensions.push_back({(int64_t)(w - 1), 0, false, false, false});
            pvdm.is_vector_or_array = true;
        }
        if (pvdm.is_vector_or_array) {
            result.var_dimensions[scope + "." + p.name] = pvdm;
            result.var_dimensions[p.name] = pvdm;
        }
    }

    for (auto& s : mod->signals) {
        uint32_t elem_w = 1;
        if (!s.type_name.empty()) {
            uint32_t tw = get_type_width(s.type_name, scope);
            if (tw > 0) elem_w = tw;
        }
        uint32_t w = elem_w;
        bool has_explicit_packed = false;
        if (!s.packed_dimensions.empty()) {
            has_explicit_packed = true;
            uint32_t packed_mult = 1;
            for (const auto& pdim : s.packed_dimensions) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(pdim.left_expr.get(), scope));
                int64_t b2 = pdim.right_expr ? eval_const_signed_val(eval_const_expr(pdim.right_expr.get(), scope)) : 0;
                packed_mult *= (uint32_t)(std::abs(b1 - b2) + 1);
            }
            w = elem_w * packed_mult;
        } else if (s.msb_expr && s.lsb_expr) {
            auto scoped_td_it = result.simple_types.find(scope + "." + s.type_name);
            if (!s.type_name.empty() && scoped_td_it != result.simple_types.end()) {
                w = scoped_td_it->second.width;
            } else if (elem_w > 1) {
                w = elem_w;
            } else {
                has_explicit_packed = true;
                int64_t msb = eval_const_signed_val(eval_const_expr(s.msb_expr.get(), scope));
                int64_t lsb = eval_const_signed_val(eval_const_expr(s.lsb_expr.get(), scope));
                w = (uint32_t)(std::abs(msb - lsb) + 1);
            }
        }

        const VariableDimMetadata* type_meta = nullptr;
        bool has_scoped_vdm = false;
        auto scoped_vdm_it = result.var_dimensions.find(scope + "." + s.type_name);
        if (!s.type_name.empty() && scoped_vdm_it != result.var_dimensions.end()) {
            type_meta = &scoped_vdm_it->second;
            has_scoped_vdm = true;
        } else if (!s.type_name.empty() &&
                   !find_struct_type(s.type_name, scope) &&
                   result.simple_types.find(scope + "." + s.type_name) == result.simple_types.end() &&
                   result.var_to_struct_type.find(scope + "." + s.type_name) == result.var_to_struct_type.end()) {
            type_meta = Parser::find_type_dim_metadata(s.type_name);
        }
        if (type_meta && !has_explicit_packed && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0 && (has_scoped_vdm || elem_w <= 1)) {
            uint32_t pw = 1;
            for (const auto& d : type_meta->dimensions) {
                pw *= (uint32_t)d.size();
            }
            if (pw > 0) w = pw;
        }
        bool has_unpacked_type = (type_meta && type_meta->unpacked_dims > 0);

        if (s.is_associative_array) {
            std::string aa_scope = scope + "." + s.name;
            bool is_2st = (s.type_name == "bit" || s.type_name == "int" || s.type_name == "byte" || s.type_name == "shortint" || s.type_name == "longint");
            result.assoc_array_map[aa_scope] = AssociativeArrayObject(aa_scope, w, s.is_signed, s.assoc_key_type, s.assoc_key_width, is_2st);
            if (s.default_value) {
                if (auto ucat = dynamic_cast<UnpackedConcatNode*>(s.default_value.get())) {
                    for (const auto& elem : ucat->elements) {
                        if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                            if (pm->member_name == "default") {
                                result.assoc_array_map[aa_scope].has_default_val = true;
                                result.assoc_array_map[aa_scope].default_val = eval_const_logic_val(pm->value.get(), scope);
                            }
                        }
                    }
                }
            }
            if (debug_out) {
                *debug_out << "     * Associative Array allocated: " << aa_scope 
                           << " [" << w << "-bit, key=" << s.assoc_key_type << " (" << s.assoc_key_width << "-bit), 2state=" << is_2st << "]\n";
            }
        } else if (s.is_dynamic_array) {
            std::string da_scope = scope + "." + s.name;
            bool is_real = (s.type_name == "real" || s.type_name == "shortreal");
            bool is_4st = (!is_real && s.type_name != "bit" && s.type_name != "byte" && s.type_name != "shortint" && s.type_name != "int" && s.type_name != "longint");
            auto dao = DynamicArrayObject(da_scope, w, s.is_signed);
            dao.is_four_state = is_4st;
            dao.is_real = is_real;
            if (s.default_value) {
                if (auto new_arr = dynamic_cast<NewArrayNode*>(s.default_value.get())) {
                    uint64_t sz = eval_const_expr(new_arr->size_expr.get(), scope);
                    dao.allocate((size_t)sz);
                    if (new_arr->copy_source_expr) {
                        if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                            for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                dao.set_elem(i, eval_const_logic_val(uc->elements[i].get(), scope));
                            }
                        } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                            for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                dao.set_elem(i, eval_const_logic_val(cat->elements[i].get(), scope));
                            }
                        } else {
                            try {
                                LogicVal init_val = eval_const_logic_val(new_arr->copy_source_expr.get(), scope);
                                for (size_t i = 0; i < (size_t)sz; ++i) {
                                    dao.set_elem(i, init_val);
                                }
                            } catch (...) {}
                        }
                    }
                }
            }
            result.dynamic_array_map[da_scope] = std::move(dao);
            if (parent_scope.empty()) {
                result.dynamic_array_map[s.name] = result.dynamic_array_map[da_scope];
            }
            if (debug_out) {
                *debug_out << "     * Dynamic Array allocated: " << da_scope 
                           << " [" << w << "-bit]\n";
            }
        } else if (s.is_queue) {
            int64_t max_bound = -1;
            if (s.queue_bound_expr) {
                max_bound = (int64_t)eval_const_expr(s.queue_bound_expr.get(), scope);
            }
            std::string q_scope = scope + "." + s.name;
            bool is_r = (s.type_name == "real" || s.type_name == "shortreal");
            bool is_str = (s.type_name == "string");
            bool is_2st = (!is_r && !is_str && (s.type_name == "bit" || s.type_name == "byte" || s.type_name == "shortint" || s.type_name == "longint"));
            result.queue_map[q_scope] = QueueObject(q_scope, w, s.is_signed, max_bound, is_r, is_str, is_2st);
            if (debug_out) {
                *debug_out << "     * Queue allocated: " << q_scope 
                           << " [" << w << "-bit, bound=" << max_bound << "]\n";
            }
        } else if (s.is_array || has_unpacked_type) {
            std::vector<ArrayDimInfo> all_dims;
            uint32_t total_depth = 1;
            uint32_t unpacked_cnt = 0;
            if (has_unpacked_type) {
                all_dims = type_meta->dimensions;
                unpacked_cnt = type_meta->unpacked_dims;
                for (const auto& d : all_dims) {
                    if (d.is_unpacked) total_depth *= (uint32_t)d.size();
                }
                uint32_t pw = 1;
                for (const auto& d : all_dims) {
                    if (!d.is_unpacked) pw *= (uint32_t)d.size();
                }
                if (pw > 0) w = pw;
            } else if (!s.unpacked_dimensions.empty()) {
                for (const auto& udim : s.unpacked_dimensions) {
                    int64_t b1 = eval_const_signed_val(eval_const_expr(udim.left_expr.get(), scope));
                    int64_t b2 = udim.right_expr ? eval_const_signed_val(eval_const_expr(udim.right_expr.get(), scope)) : 0;
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    all_dims.push_back(info);
                    total_depth *= (uint32_t)info.size();
                }
            } else {
                int64_t b1 = 0;
                int64_t b2 = 0;
                if (s.bound1_expr && s.bound2_expr) {
                    b1 = eval_const_signed_val(eval_const_expr(s.bound1_expr.get(), scope));
                    b2 = eval_const_signed_val(eval_const_expr(s.bound2_expr.get(), scope));
                } else if (s.bound1_expr) {
                    uint32_t d = (uint32_t)eval_const_expr(s.bound1_expr.get(), scope);
                    b1 = 0;
                    b2 = d > 0 ? (int64_t)(d - 1) : 0;
                }
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = true;
                all_dims.push_back(info);
                total_depth = (uint32_t)info.size();
            }
            if (!has_unpacked_type) unpacked_cnt = (uint32_t)all_dims.size();

            // Packed dimensions
            if (!has_unpacked_type) {
                if (!s.packed_dimensions.empty()) {
                    for (const auto& pdim : s.packed_dimensions) {
                        int64_t b1 = eval_const_signed_val(eval_const_expr(pdim.left_expr.get(), scope));
                        int64_t b2 = pdim.right_expr ? eval_const_signed_val(eval_const_expr(pdim.right_expr.get(), scope)) : 0;
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = false;
                        all_dims.push_back(info);
                    }
                } else if (s.msb_expr) {
                    int64_t b1 = eval_const_signed_val(eval_const_expr(s.msb_expr.get(), scope));
                    int64_t b2 = s.lsb_expr ? eval_const_signed_val(eval_const_expr(s.lsb_expr.get(), scope)) : 0;
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = false;
                    all_dims.push_back(info);
                } else if (s.type_name == "int" || s.type_name == "integer") {
                    all_dims.push_back({31, 0, false, false, false});
                } else if (s.type_name == "byte") {
                    all_dims.push_back({7, 0, false, false, false});
                } else if (s.type_name == "shortint") {
                    all_dims.push_back({15, 0, false, false, false});
                } else if (s.type_name == "longint" || s.type_name == "time") {
                    all_dims.push_back({63, 0, false, false, false});
                }
            }

            std::string mem_scope = scope + "." + s.name;
            int64_t b1_first = all_dims.empty() ? 0 : all_dims[0].left;
            int64_t b2_first = all_dims.empty() ? 0 : all_dims[0].right;
            MemoryArray marr(mem_scope, w, total_depth, b1_first, b2_first);
            if (s.type_name == "real" || s.type_name == "shortreal") {
                marr.is_real = true;
                for (auto& wrd : marr.words) wrd = LogicVal(0.0);
            }
            marr.dimensions = all_dims;
            marr.unpacked_dims_count = unpacked_cnt;
            for (const auto& d : all_dims) {
                if (!d.is_unpacked) {
                    marr.packed_lsb = std::min(d.left, d.right);
                    break;
                }
            }
            result.memory_map[mem_scope] = marr;

            VariableDimMetadata vdm;
            vdm.name = mem_scope;
            vdm.dimensions = all_dims;
            vdm.unpacked_dims = unpacked_cnt;
            vdm.is_vector_or_array = true;
            result.var_dimensions[mem_scope] = vdm;
            result.var_dimensions[s.name] = vdm;

            if (s.is_class_handle) {
                result.class_handle_names.insert(mem_scope);
                result.class_handle_names.insert(s.name);
                result.var_to_class_type[mem_scope] = s.class_type_name;
                result.var_to_class_type[s.name] = s.class_type_name;
            }

            if (debug_out) {
                *debug_out << "     * Memory allocated: " << mem_scope 
                           << " [" << w << "-bit x " << total_depth << " words]\n";
            }
        } else {
            size_t sid = get_or_create_net(scope + "." + s.name, w, s.is_signed, s.net_kind);
            VariableDimMetadata svdm;
            svdm.name = scope + "." + s.name;
            if (s.is_dynamic_array) {
                svdm.is_dynamic = true;
                svdm.is_vector_or_array = true;
                svdm.unpacked_dims = 1;
            } else if (s.is_queue) {
                svdm.is_queue = true;
                svdm.is_vector_or_array = true;
                svdm.unpacked_dims = 1;
            } else if (!s.packed_dimensions.empty()) {
                uint32_t p_total = 1;
                for (const auto& pdim : s.packed_dimensions) {
                    int64_t b1 = eval_const_signed_val(eval_const_expr(pdim.left_expr.get(), scope));
                    int64_t b2 = pdim.right_expr ? eval_const_signed_val(eval_const_expr(pdim.right_expr.get(), scope)) : 0;
                    svdm.dimensions.push_back({b1, b2, false, false, false});
                    p_total *= (uint32_t)(std::abs(b1 - b2) + 1);
                }
                if (elem_w > 1 && w > p_total) {
                    if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                        for (const auto& td_dim : type_meta->dimensions) {
                            svdm.dimensions.push_back(td_dim);
                        }
                    } else {
                        svdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
                    }
                }
                svdm.is_vector_or_array = true;
            } else if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                svdm.dimensions = type_meta->dimensions;
                svdm.unpacked_dims = 0;
                svdm.is_vector_or_array = true;
            } else if (s.msb_expr) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(s.msb_expr.get(), scope));
                int64_t b2 = s.lsb_expr ? eval_const_signed_val(eval_const_expr(s.lsb_expr.get(), scope)) : 0;
                svdm.dimensions.push_back({b1, b2, false, false, false});
                uint32_t dim_w = (uint32_t)(std::abs(b1 - b2) + 1);
                if (elem_w > 1 && w > dim_w) {
                    svdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
                }
                svdm.is_vector_or_array = true;
            } else if (s.type_name == "int" || s.type_name == "integer") {
                svdm.dimensions.push_back({31, 0, false, false, false});
                svdm.is_vector_or_array = true;
            } else if (s.type_name == "byte") {
                svdm.dimensions.push_back({7, 0, false, false, false});
                svdm.is_vector_or_array = true;
            } else if (s.type_name == "shortint") {
                svdm.dimensions.push_back({15, 0, false, false, false});
                svdm.is_vector_or_array = true;
            } else if (s.type_name == "longint" || s.type_name == "time") {
                svdm.dimensions.push_back({63, 0, false, false, false});
                svdm.is_vector_or_array = true;
            } else if (w > 1) {
                svdm.dimensions.push_back({(int64_t)(w - 1), 0, false, false, false});
                svdm.is_vector_or_array = true;
            }
            if (svdm.is_vector_or_array) {
                result.var_dimensions[scope + "." + s.name] = svdm;
                result.var_dimensions[s.name] = svdm;
            }
            if (s.is_chandle || s.type_name == "chandle") {
                result.netlist[sid].is_chandle = true;
                result.netlist[sid].type_name = "chandle";
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.chandle_names.insert(scope + "." + s.name);
                result.chandle_names.insert(s.name);
            }
            if (s.is_semaphore || s.type_name == "semaphore") {
                result.netlist[sid].is_semaphore = true;
                result.netlist[sid].type_name = "semaphore";
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.semaphore_handle_names.insert(scope + "." + s.name);
                result.semaphore_handle_names.insert(s.name);
            }
            if (s.is_mailbox || s.type_name == "mailbox") {
                result.netlist[sid].is_mailbox = true;
                result.netlist[sid].type_name = "mailbox";
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.mailbox_handle_names.insert(scope + "." + s.name);
                result.mailbox_handle_names.insert(s.name);
            }
            if (s.is_open_array) {
                result.open_array_names.insert(scope + "." + s.name);
                result.open_array_names.insert(s.name);
            }
            if (s.type_name == "string") {
                result.netlist[sid].type_name = "string";
                result.netlist[sid].value = LogicVal::make_string("");
                result.netlist[sid].prev_value = LogicVal::make_string("");
                result.string_net_names.insert(scope + "." + s.name);
                result.string_net_names.insert(s.name);
            }
            if (s.is_class_handle) {
                result.netlist[sid].is_class_handle = true;
                result.netlist[sid].type_name = s.class_type_name;
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.class_handle_names.insert(scope + "." + s.name);
                result.class_handle_names.insert(s.name);
                result.var_to_class_type[scope + "." + s.name] = s.class_type_name;
                result.var_to_class_type[s.name] = s.class_type_name;
                if (s.default_value && dynamic_cast<ClassNewNode*>(s.default_value.get())) {
                    result.initial_class_handles.push_back({sid, s.class_type_name});
                }
            }
            if (s.is_covergroup_handle) {
                result.netlist[sid].is_covergroup_handle = true;
                result.netlist[sid].covergroup_type_name = s.covergroup_type_name;
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.covergroup_handle_names.insert(scope + "." + s.name);
                result.covergroup_handle_names.insert(s.name);
                result.var_to_covergroup_type[scope + "." + s.name] = s.covergroup_type_name;
                result.var_to_covergroup_type[s.name] = s.covergroup_type_name;
            }
            if (s.is_virtual_interface) {
                result.netlist[sid].is_virtual_interface = true;
                result.netlist[sid].interface_name = s.interface_name;
                result.netlist[sid].modport_name = s.modport_name;
                result.netlist[sid].value = LogicVal(64, 0, 0);
                result.netlist[sid].prev_value = LogicVal(64, 0, 0);
                result.virtual_interface_names.insert(scope + "." + s.name);
                result.virtual_interface_names.insert(s.name);
            }
            if (s.is_2state || s.type_name == "bit" || s.type_name == "byte" ||
                s.type_name == "shortint" || s.type_name == "longint" || s.type_name == "int") {
                result.netlist[sid].type_name = s.type_name;
                result.netlist[sid].is_2state = true;
                result.netlist[sid].value = LogicVal(w, 0, 0, s.is_signed);
                result.netlist[sid].prev_value = LogicVal(w, 0, 0, s.is_signed);
            } else if (s.type_name == "real" || s.type_name == "shortreal") {
                result.netlist[sid].type_name = s.type_name;
                result.netlist[sid].value = LogicVal::make_real(0.0);
                result.netlist[sid].prev_value = LogicVal::make_real(0.0);
            }
            if (!s.type_name.empty()) {
                result.netlist[sid].type_name = s.type_name;
                result.var_to_enum_type[scope + "." + s.name] = s.type_name;
                result.var_to_enum_type[s.name] = s.type_name;
                result.var_to_struct_type[scope + "." + s.name] = s.type_name;
                result.var_to_struct_type[s.name] = s.type_name;
            }
            result.netlist[sid].is_vectored = s.is_vectored || mod->vectored_signals.count(s.name);
            if (s.default_value) {
                try {
                    uint64_t init_val = eval_const_expr(s.default_value.get(), scope);
                    LogicVal iv = LogicVal(w, init_val, 0);
                    result.netlist[sid].value = iv;
                    result.netlist[sid].prev_value = iv;
                    result.netlist[sid].modified = false;
                } catch (...) {
                    // Non-constant default value or initialization expression
                }
            } else if (!s.type_name.empty()) {
                const PackedStructType* st = find_struct_type(s.type_name, scope);
                if (st) {
                    bool has_def = false;
                    for (const auto& mem : st->members) {
                        if (mem.default_expr || mem.has_default) { has_def = true; break; }
                    }
                    if (has_def) {
                        LogicVal iv(w, 0, 0);
                        for (const auto& mem : st->members) {
                            if (mem.default_expr) {
                                LogicVal mv = eval_const_logic_val(mem.default_expr.get(), scope);
                                mv = LogicOps::cast_width(mv, mem.width, mem.is_signed);
                                iv.deposit_slice(mem.offset, mem.width, mv);
                            } else if (mem.has_default) {
                                iv.deposit_slice(mem.offset, mem.width, mem.default_val);
                            }
                        }
                        result.netlist[sid].value = iv;
                        result.netlist[sid].prev_value = iv;
                        result.netlist[sid].modified = false;
                    }
                }
            }
        }
    }

    for (auto& t : mod->tasks) {
        t->scope = scope;
        for (auto& p : t->ports) {
            if (p.msb_expr && p.lsb_expr) {
                try {
                    uint64_t msb = eval_const_expr(p.msb_expr.get(), scope);
                    uint64_t lsb = eval_const_expr(p.lsb_expr.get(), scope);
                    p.width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                } catch (...) {}
            }
        }
        result.task_map[scope + "." + t->name] = t.get();
        result.task_map[t->name] = t.get();
    }

    for (auto& f : mod->functions) {
        f->scope = scope;
        if (f->return_msb_expr && f->return_lsb_expr) {
            try {
                uint64_t msb = eval_const_expr(f->return_msb_expr.get(), scope);
                uint64_t lsb = eval_const_expr(f->return_lsb_expr.get(), scope);
                f->return_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
            } catch (...) {}
        }
        for (auto& in_p : f->inputs) {
            if (in_p.msb_expr && in_p.lsb_expr) {
                try {
                    uint64_t msb = eval_const_expr(in_p.msb_expr.get(), scope);
                    uint64_t lsb = eval_const_expr(in_p.lsb_expr.get(), scope);
                    in_p.width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                } catch (...) {}
            }
        }
        result.function_map[scope + "." + f->name] = f.get();
        result.function_map[f->name] = f.get();
    }

    for (auto& dpi : mod->dpi_imports) {
        result.dpi_import_map[scope + "." + dpi->sv_name] = dpi.get();
        result.dpi_import_map[dpi->sv_name] = dpi.get();
    }

    for (auto& exp : mod->dpi_exports) {
        result.dpi_export_map[scope + "." + exp->c_name] = exp.get();
        result.dpi_export_map[scope + "." + exp->sv_name] = exp.get();
        result.dpi_export_map[exp->c_name] = exp.get();
        result.dpi_export_map[exp->sv_name] = exp.get();
    }

    for (auto& prop : mod->properties) {
        std::string full_prop_name = scope.empty() ? prop->name : (scope + "." + prop->name);
        result.property_defs[full_prop_name] = prop;
        result.property_defs[prop->name] = prop;
        result.property_names.insert(full_prop_name);
        result.property_names.insert(prop->name);
        for (const auto& lv : prop->local_vars) {
            result.sva_local_var_names.insert(lv.name);
            result.sva_local_var_names.insert(full_prop_name + "." + lv.name);
            if (!scope.empty()) result.sva_local_var_names.insert(scope + "." + lv.name);
        }
    }

    for (auto& seq : mod->sequences) {
        std::string full_seq_name = scope.empty() ? seq->name : (scope + "." + seq->name);
        result.sequence_defs[full_seq_name] = seq;
        result.sequence_defs[seq->name] = seq;
        result.sequence_names.insert(full_seq_name);
        result.sequence_names.insert(seq->name);
        for (const auto& lv : seq->local_vars) {
            result.sva_local_var_names.insert(lv.name);
            result.sva_local_var_names.insert(full_seq_name + "." + lv.name);
            if (!scope.empty()) result.sva_local_var_names.insert(scope + "." + lv.name);
        }
    }

    // Elaborate interface instances first so their internal nets are available for generate blocks, continuous assigns, and submodules
    for (auto& inst : mod->instantiations) {
        auto it = module_defs.find(inst->module_type);
        if (it != module_defs.end() && it->second->is_interface) {
            elaborate_instantiation_node(inst.get(), scope, module_defs, debug_out);
        }
    }

    for (auto& ca : mod->continuous_assigns) {
        if (ca->target_name.empty() && ca->concat_targets.empty() && !ca->stream_target) {
            continue;
        }
        std::string scoped_target = ca->target_name.empty() ? "" : (scope + "." + ca->target_name);
        if (!ca->target_name.empty()) {
        if (result.covergroup_handle_names.find(scoped_target) != result.covergroup_handle_names.end() ||
            result.covergroup_handle_names.find(ca->target_name) != result.covergroup_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to covergroup handle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 19");
        }
        if (result.class_handle_names.find(scoped_target) != result.class_handle_names.end() ||
            result.class_handle_names.find(ca->target_name) != result.class_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to class handle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 8.4");
        }
        if (result.queue_map.find(scoped_target) != result.queue_map.end() ||
            result.queue_map.find(ca->target_name) != result.queue_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to queue '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.10.4");
        }
        if (result.dynamic_array_map.find(scoped_target) != result.dynamic_array_map.end() ||
            result.dynamic_array_map.find(ca->target_name) != result.dynamic_array_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to dynamic array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.5");
        }
        if (result.assoc_array_map.find(scoped_target) != result.assoc_array_map.end() ||
            result.assoc_array_map.find(ca->target_name) != result.assoc_array_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to associative array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.8");
        }
        if (result.property_names.find(scoped_target) != result.property_names.end() ||
            result.property_names.find(ca->target_name) != result.property_names.end() ||
            mod->property_map.find(ca->target_name) != mod->property_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to property '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.sequence_names.find(scoped_target) != result.sequence_names.end() ||
            result.sequence_names.find(ca->target_name) != result.sequence_names.end() ||
            mod->sequence_map.find(ca->target_name) != mod->sequence_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to sequence '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.assertion_names.find(scoped_target) != result.assertion_names.end() ||
            result.assertion_names.find(ca->target_name) != result.assertion_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to assertion '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.chandle_names.find(scoped_target) != result.chandle_names.end() ||
            result.chandle_names.find(ca->target_name) != result.chandle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to chandle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 35.5.4");
        }
        if (result.semaphore_handle_names.find(scoped_target) != result.semaphore_handle_names.end() ||
            result.semaphore_handle_names.find(ca->target_name) != result.semaphore_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to semaphore '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 15.3");
        }
        if (result.mailbox_handle_names.find(scoped_target) != result.mailbox_handle_names.end() ||
            result.mailbox_handle_names.find(ca->target_name) != result.mailbox_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to mailbox '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 15.4");
        }
        if (result.open_array_names.find(scoped_target) != result.open_array_names.end() ||
            result.open_array_names.find(ca->target_name) != result.open_array_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to open array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 35.5.6.1");
        }
        if (result.sva_local_var_names.find(scoped_target) != result.sva_local_var_names.end() ||
            result.sva_local_var_names.find(ca->target_name) != result.sva_local_var_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to sequence or property local variable '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16.10");
        }
        std::string base_target = ca->target_name;
        auto dot_p = ca->target_name.find('.');
        if (dot_p != std::string::npos) {
            base_target = ca->target_name.substr(0, dot_p);
        }
        std::string scoped_base_target = scope + "." + base_target;
        if (result.virtual_interface_names.find(scoped_target) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(ca->target_name) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(scoped_base_target) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(base_target) != result.virtual_interface_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment driving through virtual interface '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 25.9");
        }
        if (mod->is_program) {
            bool drives_external = false;
            for (const auto& p : mod->ports) {
                if (p.name == ca->target_name && (p.direction == "output" || p.direction == "inout")) {
                    drives_external = true;
                    break;
                }
            }
            if (ca->target_name.find('.') != std::string::npos) {
                drives_external = true;
            }
            if (drives_external) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment in program '" + mod->name + "' driving external net '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 24.3");
            }
        }
        }
        std::function<void(ExpressionNode*)> check_expr = [&](ExpressionNode* expr) {
            if (!expr) return;
            if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
                std::string s_id = scope + "." + id->name;
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(id->name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup handle '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(id->name) != result.class_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class handle '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 8.4");
                }
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(id->name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(id->name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(id->name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                if (result.property_names.find(s_id) != result.property_names.end() ||
                    result.property_names.find(id->name) != result.property_names.end() ||
                    mod->property_map.find(id->name) != mod->property_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: property '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.sequence_names.find(s_id) != result.sequence_names.end() ||
                    result.sequence_names.find(id->name) != result.sequence_names.end() ||
                    mod->sequence_map.find(id->name) != mod->sequence_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.assertion_names.find(s_id) != result.assertion_names.end() ||
                    result.assertion_names.find(id->name) != result.assertion_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: assertion '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.chandle_names.find(s_id) != result.chandle_names.end() ||
                    result.chandle_names.find(id->name) != result.chandle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: chandle '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 35.5.4");
                }
                if (result.semaphore_handle_names.find(s_id) != result.semaphore_handle_names.end() ||
                    result.semaphore_handle_names.find(id->name) != result.semaphore_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: semaphore '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 15.3");
                }
                if (result.mailbox_handle_names.find(s_id) != result.mailbox_handle_names.end() ||
                    result.mailbox_handle_names.find(id->name) != result.mailbox_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: mailbox '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 15.4");
                }
                if (result.string_net_names.find(s_id) != result.string_net_names.end() ||
                    result.string_net_names.find(id->name) != result.string_net_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string variable '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 6.16");
                }
                if (result.open_array_names.find(s_id) != result.open_array_names.end() ||
                    result.open_array_names.find(id->name) != result.open_array_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: open array handle '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 35.5.6.1");
                }
                if (result.sva_local_var_names.find(s_id) != result.sva_local_var_names.end() ||
                    result.sva_local_var_names.find(id->name) != result.sva_local_var_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence or property local variable '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16.10");
                }
                if (result.virtual_interface_names.find(s_id) != result.virtual_interface_names.end() ||
                    result.virtual_interface_names.find(id->name) != result.virtual_interface_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: virtual interface '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 25.9");
                }
            } else if (dynamic_cast<SequenceMatchItemNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sequence match item used in continuous assignment per IEEE 1800-2023 section 16.10 & 16.11");
            } else if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
                std::string s_id = scope + "." + ma->var_name;
                if (result.virtual_interface_names.find(s_id) != result.virtual_interface_names.end() ||
                    result.virtual_interface_names.find(ma->var_name) != result.virtual_interface_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: virtual interface dereference '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 25.9");
                }
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(ma->var_name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup item '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(ma->var_name) != result.class_handle_names.end() ||
                    ma->var_name == "this" || ma->var_name == "super") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class property '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 8.4");
                }
            } else if (dynamic_cast<SysCastCallNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '$cast' used in continuous assignment per IEEE 1800-2023 section 8.16");
            } else if (dynamic_cast<NullNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'null' literal used in continuous assignment per IEEE 1800-2023 section 8.4");
            } else if (dynamic_cast<ClassNewNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class constructor 'new()' used in continuous assignment per IEEE 1800-2023 section 8.7");
            } else if (dynamic_cast<ThisNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'this' used in continuous assignment per IEEE 1800-2023 section 8.11");
            } else if (dynamic_cast<RandomizeCallNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'randomize()' used in continuous assignment per IEEE 1800-2023 section 18");
            } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
                std::string s_id = scope + "." + idx->name;
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(idx->name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(idx->name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(idx->name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                check_expr(idx->msb_expr.get());
                check_expr(idx->lsb_expr.get());
            } else if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
                if (Parser::global_packages.find(smc->class_type_name) == Parser::global_packages.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: static class method '" + smc->class_type_name + "::" + smc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 8.25");
                }
            } else if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
                if (Parser::global_packages.find(sma->class_type_name) == Parser::global_packages.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: static class member '" + sma->class_type_name + "::" + sma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 8.25");
                }
            } else if (auto mc = dynamic_cast<MethodCallNode*>(expr)) {
                std::string s_id = scope + "." + mc->var_name;
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(mc->var_name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(mc->var_name) != result.class_handle_names.end() ||
                    mc->var_name == "this") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 8.5");
                }
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(mc->var_name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(mc->var_name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(mc->var_name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                if (result.memory_map.find(s_id) != result.memory_map.end() ||
                    result.memory_map.find(mc->var_name) != result.memory_map.end() ||
                    result.open_array_names.find(s_id) != result.open_array_names.end() ||
                    result.open_array_names.find(mc->var_name) != result.open_array_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.12");
                }
                if (mc->method_name == "len" || mc->method_name == "putc" || mc->method_name == "getc" ||
                    mc->method_name == "toupper" || mc->method_name == "tolower" || mc->method_name == "compare" ||
                    mc->method_name == "icompare" || mc->method_name == "substr" || mc->method_name == "atoi" ||
                    mc->method_name == "atohex" || mc->method_name == "atooct" || mc->method_name == "atobin" ||
                    mc->method_name == "atoreal") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 6.16");
                }
                for (auto& a : mc->args) check_expr(a.get());
            } else if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
                if (bin->op == "==" || bin->op == "!=") {
                    auto is_null = [](ExpressionNode* e) {
                        return dynamic_cast<NullNode*>(e) != nullptr;
                    };
                    auto is_chandle_expr = [&](ExpressionNode* e) {
                        if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                            std::string s_id = scope + "." + id->name;
                            return (result.chandle_names.find(s_id) != result.chandle_names.end() ||
                                    result.chandle_names.find(id->name) != result.chandle_names.end());
                        }
                        return false;
                    };
                    if ((is_chandle_expr(bin->lhs.get()) && is_null(bin->rhs.get())) ||
                        (is_null(bin->lhs.get()) && is_chandle_expr(bin->rhs.get()))) {
                        return;
                    }
                }
                check_expr(bin->lhs.get());
                check_expr(bin->rhs.get());
            } else if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
                check_expr(un->operand.get());
            } else if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
                check_expr(ter->condition.get());
                check_expr(ter->true_expr.get());
                check_expr(ter->false_expr.get());
            } else if (auto sf = dynamic_cast<SysSampledFuncNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sampled value function '" + sf->func_name + "' used in continuous assignment per IEEE 1800-2023 section 16.9.3");
            } else if (dynamic_cast<SequenceRepetitionNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] SVA sequence repetition operator used outside sequence/property context in continuous assignment per IEEE 1800-2023 section 16.9.2");
            } else if (dynamic_cast<SequenceConcatNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] SVA sequence concatenation used outside sequence/property context in continuous assignment per IEEE 1800-2023 section 16.9.2");
            } else if (auto sc = dynamic_cast<StreamingConcatNode*>(expr)) {
                if (sc->slice_size) check_expr(sc->slice_size.get());
                for (auto& item : sc->stream_items) {
                    check_expr(item.get());
                }
            } else if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
                if (result.dpi_import_map.find(fc->func_name) != result.dpi_import_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C foreign function '" + fc->func_name + "' used in continuous assignment per IEEE 1800-2023 section 35");
                }
                if (result.dpi_export_map.find(fc->func_name) != result.dpi_export_map.end() ||
                    result.dpi_export_map.find(scope + "." + fc->func_name) != result.dpi_export_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C exported function '" + fc->func_name + "' used in continuous assignment per IEEE 1800-2023 section 35");
                }
                for (auto& a : fc->args) check_expr(a.get());
            } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
                size_t nid = resolve_target_net_id(idx->name, scope);
                if (nid != (size_t)-1) {
                    if (result.netlist[nid].is_vectored) {
                        throw std::runtime_error("Bit-select or part-select on vectored net '" + idx->name + "' is illegal per IEEE 1800-2023 6.9.2");
                    }
                    if (result.netlist[nid].type_name == "real" || result.netlist[nid].type_name == "shortreal" || result.netlist[nid].value.is_real) {
                        throw std::runtime_error("Bit-select or part-select on real data type is illegal: '" + idx->name + "' per IEEE 1800-2023 6.12");
                    }
                }
                if (idx->msb_expr) {
                    if (auto id_idx = dynamic_cast<IdentifierNode*>(idx->msb_expr.get())) {
                        size_t inid = resolve_target_net_id(id_idx->name, scope);
                        if (inid != (size_t)-1 && (result.netlist[inid].type_name == "real" || result.netlist[inid].value.is_real)) {
                            throw std::runtime_error("Bit-select index cannot be real: '" + id_idx->name + "' per IEEE 1800-2023 6.12");
                        }
                    }
                    check_expr(idx->msb_expr.get());
                }
                if (idx->lsb_expr) check_expr(idx->lsb_expr.get());
            }
        };
        if (ca->stream_target) {
            check_expr(ca->rhs.get());
            continue;
        }
        if (!ca->concat_targets.empty()) {
            check_expr(ca->rhs.get());
            auto concat_rhs = dynamic_cast<ConcatNode*>(ca->rhs.get());
            if (concat_rhs && concat_rhs->elements.size() == ca->concat_targets.size()) {
                for (size_t i = 0; i < ca->concat_targets.size(); ++i) {
                    const auto& tname = ca->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if (i < ca->concat_target_exprs.size() && ca->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca->concat_target_exprs[i].get(), scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                        size_t tid = (size_t)-1;
                        if (result.net_map.find(scoped_t) != result.net_map.end()) tid = result.net_map.at(scoped_t);
                        else if (result.net_map.find(tname) != result.net_map.end()) tid = result.net_map.at(tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, concat_rhs->elements[i]->clone());
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, t_slice, rhs_ptr});
                }
            } else {
                uint32_t cur_offset = 0;
                for (int i = (int)ca->concat_targets.size() - 1; i >= 0; --i) {
                    const auto& tname = ca->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if ((size_t)i < ca->concat_target_exprs.size() && ca->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca->concat_target_exprs[i].get(), scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                        size_t tid = (size_t)-1;
                        if (result.net_map.find(scoped_t) != result.net_map.end()) tid = result.net_map.at(scoped_t);
                        else if (result.net_map.find(tname) != result.net_map.end()) tid = result.net_map.at(tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    size_t tid = t_slice.net_id;
                    uint32_t target_offset = t_slice.offset;
                    uint32_t w = t_slice.width;

                    std::unique_ptr<ExpressionNode> elem_rhs = nullptr;
                    if (auto id_node = dynamic_cast<IdentifierNode*>(ca->rhs.get())) {
                        if (w == 1) {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name, std::make_unique<NumberNode>(cur_offset, 32));
                        } else {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name,
                                std::make_unique<NumberNode>(cur_offset + w - 1, 32),
                                std::make_unique<NumberNode>(cur_offset, 32));
                        }
                    } else {
                        std::unique_ptr<ExpressionNode> shifted = ca->rhs->clone();
                        if (cur_offset > 0) {
                            shifted = std::make_unique<BinaryOpNode>(">>", std::move(shifted), std::make_unique<NumberNode>(cur_offset, 32));
                        }
                        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                        elem_rhs = std::make_unique<BinaryOpNode>("&", std::move(shifted), std::make_unique<NumberNode>(mask, w));
                    }
                    cur_offset += w;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, std::move(elem_rhs));
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, {tid, target_offset, w}, rhs_ptr});
                }
            }
            continue;
        }
        if (ca->target_index_expr) {
            check_expr(ca->target_index_expr.get());
            size_t nid = resolve_target_net_id(ca->target_name, scope);
            if (nid != (size_t)-1) {
                if (result.netlist[nid].is_vectored) {
                    throw std::runtime_error("Bit-select or part-select on vectored net '" + ca->target_name + "' is illegal per IEEE 1800-2023 6.9.2");
                }
                if (result.netlist[nid].type_name == "real" || result.netlist[nid].value.is_real) {
                    throw std::runtime_error("Bit-select or part-select on real data type is illegal: '" + ca->target_name + "' per IEEE 1800-2023 6.12");
                }
            }
            check_expr(ca->rhs.get());
            size_t tid = (size_t)-1;
            std::string full_combined = ca->member_name.empty() ? ca->target_name : (ca->target_name + "." + ca->member_name);
            tid = get_net_id(scope, full_combined);
            if (tid == (size_t)-1) {
                tid = get_net_id(scope, ca->target_name);
            }
            if (tid == (size_t)-1) {
                std::string tname = full_combined;
                size_t dot_pos = tname.rfind('.');
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    size_t b_tid = get_net_id(scope, base);
                    if (b_tid != (size_t)-1) { tid = b_tid; break; }
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
            if (tid == (size_t)-1 && !ca->member_name.empty()) {
                try {
                    ExpressionNode* idx_expr_to_eval = ca->target_index_expr.get();
                    if (auto idx_sel = dynamic_cast<IndexSelectNode*>(idx_expr_to_eval)) {
                        if (idx_sel->msb_expr) idx_expr_to_eval = idx_sel->msb_expr.get();
                    }
                    uint64_t inst_idx = eval_const_expr(idx_expr_to_eval, scope);
                    std::string inst_net = ca->target_name + "[" + std::to_string(inst_idx) + "]." + ca->member_name;
                    size_t inst_nid = get_net_id(scope, inst_net);
                    if (inst_nid != (size_t)-1) {
                        NetSliceRef slice{inst_nid, 0, result.netlist[inst_nid].width};
                        if (ca->has_member_select && ca->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                            uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb;
                            slice.width = sub_w;
                        }
                        auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                        auto rhs_ptr = new_ca->rhs.get();
                        result.generated_continuous_assigns.push_back(std::move(new_ca));
                        result.continuous_assigns.push_back({scope, slice, rhs_ptr});
                        continue;
                    }
                } catch (...) {}
            }
            if (tid != (size_t)-1) {
                NetSliceRef slice{tid, 0, 1};
                uint32_t d1_width = 1;
                int64_t base_low = 0;
                std::string full_name = result.netlist[tid].name;
                auto it_vdm = result.var_dimensions.find(full_name);
                if (it_vdm == result.var_dimensions.end()) it_vdm = result.var_dimensions.find(ca->target_name);
                if (it_vdm == result.var_dimensions.end() && tid != (size_t)-1 && !result.netlist[tid].type_name.empty()) {
                    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(result.netlist[tid].type_name);
                    if (tmeta && !tmeta->dimensions.empty()) {
                        VariableDimMetadata vdm = *tmeta;
                        vdm.name = full_name;
                        result.var_dimensions[full_name] = vdm;
                        it_vdm = result.var_dimensions.find(full_name);
                    }
                }

        if (it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    base_low = it_vdm->second.dimensions[0].low();
                    if (it_vdm->second.dimensions.size() > 1) {
                        d1_width = 1;
                        for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                            d1_width *= (uint32_t)it_vdm->second.dimensions[k].size();
                        }
                    } else if (it_vdm->second.dimensions[0].size() > 0 && result.netlist[tid].width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                        d1_width = result.netlist[tid].width / (uint32_t)it_vdm->second.dimensions[0].size();
                    }
                }
                if (auto idx_node = dynamic_cast<IndexSelectNode*>(ca->target_index_expr.get())) {
                    slice = resolve_slice_ref(idx_node, scope);
                } else {
                    uint64_t off = eval_const_expr(ca->target_index_expr.get(), scope);
                    if (base_low > 0 && off >= (uint64_t)base_low) off -= (uint64_t)base_low;
                    slice = {tid, (uint32_t)(off * d1_width), d1_width};
                }
                if (!ca->member_name.empty()) {
                    uint32_t m_off = 0;
                    uint32_t m_len = slice.width;
                    int64_t m_lsb = 0;
                    uint32_t m_ew = 1;
                    int64_t m_olow = 0;
                    if (resolve_struct_member_slice(tid, ca->member_name, scope, m_off, m_len, m_lsb, &m_ew, &m_olow)) {
                        slice.offset += m_off;
                        slice.width = m_len;
                        if (ca->has_member_select && ca->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                            uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            int64_t base_olow = (m_ew > 1) ? m_olow : m_lsb;
                            if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb * m_ew;
                            slice.width = sub_w * m_ew;
                        }
                    }
                }
                auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                auto rhs_ptr = new_ca->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(new_ca));
                result.continuous_assigns.push_back({scope, slice, rhs_ptr});
            } else {
                uint32_t bit_off = 0, bit_w = 0;
                if (auto idx = dynamic_cast<IndexSelectNode*>(ca->target_index_expr.get())) {
                    if (idx->has_bit_select && idx->bit_msb_expr) {
                        try {
                            uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), scope);
                            uint64_t b_lsb = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : b_msb;
                            if (idx->is_plus_colon) {
                                bit_off = (uint32_t)b_msb;
                                bit_w = (uint32_t)b_lsb;
                            } else if (idx->is_minus_colon) {
                                bit_off = (uint32_t)(b_msb - b_lsb + 1);
                                bit_w = (uint32_t)b_lsb;
                            } else {
                                bit_off = (uint32_t)std::min(b_msb, b_lsb);
                                bit_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            }
                        } catch (...) {}
                    }
                }
                result.memory_continuous_assigns.push_back({scope, ca->target_name, ca->target_index_expr->clone(), ca->rhs->clone(), ca->member_name, bit_off, bit_w});
            }
            continue;
        }
        {
            std::string t_id = scope + "." + ca->target_name;
            if (result.string_net_names.find(t_id) != result.string_net_names.end() ||
                result.string_net_names.find(ca->target_name) != result.string_net_names.end()) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string variable '" + ca->target_name + "' driven by continuous assignment per IEEE 1800-2023 section 6.16");
            }
        }
        check_expr(ca->rhs.get());
        size_t target_id = (size_t)-1;
        std::string effective_member = ca->member_name;
        {
            std::string full_combined = effective_member.empty() ? ca->target_name : (ca->target_name + "." + effective_member);
            size_t tid = get_net_id(scope, full_combined);
            if (tid != (size_t)-1) {
                target_id = tid;
                effective_member = "";
            } else {
                std::string tname = full_combined;
                size_t dot_pos = tname.rfind('.');
                std::string memb = "";
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    memb = tname.substr(dot_pos + 1);
                    size_t bid = get_net_id(scope, base);
                    if (bid != (size_t)-1) {
                        target_id = bid;
                        effective_member = memb;
                        break;
                    }
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
        }
        if (target_id != (size_t)-1) {
            uint32_t off = 0;
            uint32_t len = result.netlist[target_id].width;
            int64_t memb_lsb = 0;
            uint32_t memb_ew = 1;
            int64_t memb_olow = 0;
            if (!effective_member.empty()) {
                resolve_struct_member_slice(target_id, effective_member, scope, off, len, memb_lsb, &memb_ew, &memb_olow);
            }
            if (ca->has_member_select && ca->member_msb_expr) {
                uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                uint64_t sub_lsb = std::min(b_msb, b_lsb);
                int64_t base_olow = (memb_ew > 1) ? memb_olow : memb_lsb;
                if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                off += (uint32_t)sub_lsb * memb_ew;
                len = sub_w * memb_ew;
            }
            auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
            auto rhs_ptr = new_ca->rhs.get();
            result.generated_continuous_assigns.push_back(std::move(new_ca));
            result.continuous_assigns.push_back({scope, {target_id, off, len}, rhs_ptr});
        } else {
            auto mem_it = result.memory_map.find(scoped_target);
            if (mem_it == result.memory_map.end()) mem_it = result.memory_map.find(ca->target_name);
            if (mem_it != result.memory_map.end()) {
                uint32_t depth = mem_it->second.depth;
                if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca->rhs.get())) {
                    if (ucn->is_pattern && !ucn->elements.empty()) {
                        bool all_pos = true;
                        for (const auto& elem : ucn->elements) {
                            if (dynamic_cast<PatternMemberNode*>(elem.get())) {
                                all_pos = false;
                                break;
                            }
                        }
                        if (all_pos && ucn->elements.size() != depth) {
                            throw std::runtime_error("Number of elements in array assignment pattern does not match array size for '" + ca->target_name + "' per IEEE 1800-2023 10.9");
                        }
                    }
                }
                for (uint32_t k = 0; k < depth; ++k) {
                    auto idx_node = std::make_unique<NumberNode>(k, 32);
                    std::unique_ptr<ExpressionNode> rhs_elem = nullptr;
                    if (auto id_rhs = dynamic_cast<IdentifierNode*>(ca->rhs.get())) {
                        rhs_elem = std::make_unique<IndexSelectNode>(id_rhs->name, std::make_unique<NumberNode>(k, 32));
                    } else if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca->rhs.get())) {
                        if (k < ucn->elements.size()) {
                            rhs_elem = ucn->elements[k]->clone();
                        } else {
                            rhs_elem = ca->rhs->clone();
                        }
                    } else {
                        rhs_elem = ca->rhs->clone();
                    }
                    result.memory_continuous_assigns.push_back({scope, ca->target_name, std::move(idx_node), std::move(rhs_elem), ca->member_name});
                }
            } else if (ca->target_name.find('.') == std::string::npos && effective_member.empty()) {
                std::string full_target = scope.empty() ? ca->target_name : (scope + "." + ca->target_name);
                target_id = get_or_create_net(full_target, 1, false, NetKind::WIRE);
                auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                auto rhs_ptr = new_ca->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(new_ca));
                result.continuous_assigns.push_back({scope, {target_id, 0, 1}, rhs_ptr});
            }
        }
    }

    // IEEE 1800-2023 §10.6: Process alias statements
    for (auto& al : mod->aliases) {
        if (al->aliased_exprs.size() < 2) continue;
        NetSliceRef first_ref = resolve_slice_ref(al->aliased_exprs[0].get(), scope);
        if (result.netlist[first_ref.net_id].kind == NetKind::VAR) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: alias operand is a variable, only nets are permitted per IEEE 1800-2023 section 10.6");
        }
        for (size_t k = 1; k < al->aliased_exprs.size(); ++k) {
            NetSliceRef ref = resolve_slice_ref(al->aliased_exprs[k].get(), scope);
            if (result.netlist[ref.net_id].kind == NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: alias operand is a variable, only nets are permitted per IEEE 1800-2023 section 10.6");
            }
            if (ref.width != first_ref.width) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: bit width mismatch between aliased nets per IEEE 1800-2023 section 10.6");
            }
            NetKind k1 = result.netlist[first_ref.net_id].kind;
            NetKind k2 = result.netlist[ref.net_id].kind;
            if ((k1 == NetKind::WAND && k2 == NetKind::WOR) || (k1 == NetKind::WOR && k2 == NetKind::WAND)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: net type mismatch in alias per IEEE 1800-2023 section 10.6");
            }
            if (first_ref.offset == 0 && ref.offset == 0 &&
                first_ref.width == result.netlist[first_ref.net_id].width &&
                ref.width == result.netlist[ref.net_id].width) {
                alias_pairs.push_back(NetAliasPair(first_ref.net_id, ref.net_id, al->declaring_file, al->declaring_line));
            } else {
                result.slice_bindings.push_back({first_ref, ref});
                result.slice_bindings.push_back({ref, first_ref});
            }
        }
    }

    for (auto& g : mod->gates) {
        GateInstance gi;
        gi.type = g->type;
        gi.scope = scope;
        gi.udp_name = g->udp_name;
        gi.instance_name = g->instance_name;
        gi.out_target = resolve_slice_ref(g->out_expr.get(), scope);
        if (result.netlist[gi.out_target.net_id].kind == NetKind::VAR) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: gate or primitive output cannot drive variable/reg '" + result.netlist[gi.out_target.net_id].name + "' per IEEE 1800-2023 section 28 & 29");
        }
        for (auto& ie : g->in_exprs) {
            if (auto id = dynamic_cast<IdentifierNode*>(ie.get())) {
                resolve_slice_ref(id, scope);
            }
            gi.in_exprs.push_back(ie.get());
        }
        result.gates.push_back(gi);
    }

    for (auto& pd : mod->path_delays) {
        uint64_t base_delay = eval_const_expr(pd->delay_expr.get(), scope);
        uint64_t delay_ticks = base_delay * Lexer::get_timescale_ratio();
        for (const auto& s_name : pd->sources) {
            std::string scoped_s = scope + "." + s_name;
            auto it_s = result.net_map.find(scoped_s);
            if (it_s == result.net_map.end()) continue;
            size_t s_id = it_s->second;
            if (result.netlist[s_id].kind == NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: specify path terminal '" + scoped_s + "' cannot be a variable/reg per IEEE 1800-2023 section 32");
            }
            for (const auto& d_name : pd->destinations) {
                std::string scoped_d = scope + "." + d_name;
                auto it_d = result.net_map.find(scoped_d);
                if (it_d == result.net_map.end()) continue;
                size_t d_id = it_d->second;
                if (result.netlist[d_id].kind == NetKind::VAR) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: specify path terminal '" + scoped_d + "' cannot be a variable/reg per IEEE 1800-2023 section 32");
                }
                ModulePathDelay mpd;
                mpd.src_net_id = s_id;
                mpd.dst_net_id = d_id;
                mpd.cond_expr = pd->cond_expr.get();
                mpd.scope = scope;
                mpd.delay_ticks = delay_ticks;
                result.module_path_delays.push_back(mpd);
                result.netlist[d_id].value = LogicVal::make_x(result.netlist[d_id].width);
                result.netlist[d_id].prev_value = LogicVal::make_x(result.netlist[d_id].width);
            }
        }
    }

    elaborate_module_timing_checks(result, mod, scope, [&](ExpressionNode* e) { return eval_const_expr(e, scope); });

    for (const auto& ev_name : mod->events) {
        std::string scoped_ev = scope + "." + ev_name;
        size_t ev_id = result.named_events.size();
        result.named_events.push_back({scoped_ev, (uint64_t)-1, {}});
        result.named_event_map[scoped_ev] = ev_id;
        if (result.named_event_map.find(ev_name) == result.named_event_map.end()) {
            result.named_event_map[ev_name] = ev_id;
        }
    }

    for (auto& cb_node : mod->clocking_blocks) {
        ClockingBlockInstance cb_inst;
        cb_inst.name = cb_node->name;
        cb_inst.scope = scope;
        cb_inst.is_default = cb_node->is_default;
        cb_inst.clock_edge = cb_node->clock_edge;
        cb_inst.clock_signal = cb_node->clock_signal;
        cb_inst.default_input_skew = cb_node->default_input_skew;
        cb_inst.default_output_skew = cb_node->default_output_skew;

        uint64_t timescale_ratio = Lexer::get_timescale_ratio();
        if (timescale_ratio == 0) timescale_ratio = 1;

        if (cb_node->default_input_skew == "1step") {
            cb_inst.default_input_skew_type = SkewType::STEP;
        }

        uint64_t def_out_ticks = 0;
        if (!cb_node->default_output_skew.empty() && cb_node->default_output_skew != "0" && cb_node->default_output_skew != "1step") {
            try {
                def_out_ticks = std::stoull(cb_node->default_output_skew) * timescale_ratio;
            } catch (...) {}
        }
        cb_inst.default_output_skew_ticks = def_out_ticks;

        std::string clk_scoped = scope.empty() ? cb_node->clock_signal : (scope + "." + cb_node->clock_signal);
        if (result.net_map.find(clk_scoped) != result.net_map.end()) {
            cb_inst.clock_net_id = result.net_map.at(clk_scoped);
        } else if (result.net_map.find(cb_node->clock_signal) != result.net_map.end()) {
            cb_inst.clock_net_id = result.net_map.at(cb_node->clock_signal);
        }

        for (const auto& item : cb_node->items) {
            ClockingSignalInfo sinfo;
            sinfo.direction = item.direction;
            sinfo.signal_name = item.signal_name;
            std::string eff_skew = item.skew.empty() 
                ? (item.direction == "input" ? cb_node->default_input_skew : cb_node->default_output_skew) 
                : item.skew;
            sinfo.skew = eff_skew;

            if (eff_skew == "1step" || eff_skew == "#1step") {
                sinfo.is_1step = true;
                sinfo.skew_type = SkewType::STEP;
                sinfo.skew_ticks = 0;
            } else if (!eff_skew.empty() && eff_skew != "0") {
                sinfo.skew_type = SkewType::TIME;
                try {
                    sinfo.skew_ticks = std::stoull(eff_skew) * timescale_ratio;
                } catch (...) {
                    sinfo.skew_ticks = 0;
                }
            } else {
                sinfo.skew_type = SkewType::NONE;
                sinfo.skew_ticks = 0;
            }

            std::string sig_scoped = scope.empty() ? item.signal_name : (scope + "." + item.signal_name);
            if (result.net_map.find(sig_scoped) != result.net_map.end()) {
                sinfo.net_id = result.net_map.at(sig_scoped);
            } else if (result.net_map.find(item.signal_name) != result.net_map.end()) {
                sinfo.net_id = result.net_map.at(item.signal_name);
            }
            cb_inst.signals[item.signal_name] = sinfo;
            cb_inst.signal_names.push_back(item.signal_name);
        }

        size_t cb_idx = result.clocking_blocks.size();
        result.clocking_blocks.push_back(std::move(cb_inst));
        std::string full_cb_name = scope.empty() ? cb_node->name : (scope + "." + cb_node->name);
        result.clocking_block_map[full_cb_name] = cb_idx;
        result.clocking_block_map[cb_node->name] = cb_idx;

        if (cb_node->is_default || mod->default_clocking_name == cb_node->name) {
            result.default_clocking_map[scope] = cb_idx;
        }
    }

    std::function<void(StatementNode*)> check_dcns = [&](StatementNode* s) {
        if (!s) return;
        if (auto cd = dynamic_cast<CycleDelayStatementNode*>(s)) {
            if (cd->clocking_name.empty()) {
                if (mod->default_clocking_name.empty()) {
                    throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                }
            } else {
                if (mod->clocking_block_map.find(cd->clocking_name) == mod->clocking_block_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                }
            }
        } else if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
            for (auto& child : blk->statements) check_dcns(child.get());
        } else if (auto if_s = dynamic_cast<IfStatementNode*>(s)) {
            for (auto& child : if_s->then_branch) check_dcns(child.get());
            for (auto& child : if_s->else_branch) check_dcns(child.get());
        } else if (auto for_s = dynamic_cast<ForStatementNode*>(s)) {
            for (auto& child : for_s->body) check_dcns(child.get());
        } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(s)) {
            for (auto& child : wh_s->body) check_dcns(child.get());
        } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(s)) {
            for (auto& child : rep_s->body) check_dcns(child.get());
        } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(s)) {
            for (auto& child : fo_s->body) check_dcns(child.get());
        } else if (auto fork_s = dynamic_cast<ForkStatementNode*>(s)) {
            for (auto& child : fork_s->branches) check_dcns(child.get());
        }
    };
    std::unordered_map<std::string, bool> is_string_sig;
    for (const auto& s : mod->signals) {
        if (s.type_name == "string") {
            is_string_sig[s.name] = true;
        }
    }
    std::function<void(const StatementNode*)> check_string_assigns = [&](const StatementNode* s) {
        if (!s) return;
        if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
            if (!ba->lhs_targets.empty()) {
                const std::string& tgt = ba->lhs_targets[0];
                if (!is_string_sig[tgt]) {
                    if (auto id_rhs = dynamic_cast<const IdentifierNode*>(ba->rhs.get())) {
                        if (is_string_sig[id_rhs->name]) {
                            throw std::runtime_error("String variable '" + id_rhs->name + "' cannot be assigned to integral variable '" + tgt + "' per IEEE 1800-2023 section 6.16");
                        }
                    }
                }
            }
        } else if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
            if (!is_string_sig[nba->target]) {
                if (auto id_rhs = dynamic_cast<const IdentifierNode*>(nba->rhs.get())) {
                    if (is_string_sig[id_rhs->name]) {
                        throw std::runtime_error("String variable '" + id_rhs->name + "' cannot be assigned to integral variable '" + nba->target + "' per IEEE 1800-2023 section 6.16");
                    }
                }
            }
        } else if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
            for (const auto& sub : blk->statements) check_string_assigns(sub.get());
        } else if (auto ifs = dynamic_cast<const IfStatementNode*>(s)) {
            for (const auto& sub : ifs->then_branch) check_string_assigns(sub.get());
            for (const auto& sub : ifs->else_branch) check_string_assigns(sub.get());
        } else if (auto fors = dynamic_cast<const ForStatementNode*>(s)) {
            for (const auto& sub : fors->body) check_string_assigns(sub.get());
        } else if (auto whs = dynamic_cast<const WhileStatementNode*>(s)) {
            for (const auto& sub : whs->body) check_string_assigns(sub.get());
        } else if (auto frk = dynamic_cast<const ForkStatementNode*>(s)) {
            for (const auto& sub : frk->branches) check_string_assigns(sub.get());
        }
    };
    for (auto& proc : mod->processes) {
        for (auto& s : proc->body) {
            check_string_assigns(s.get());
            check_dcns(s.get());
        }
    }
    for (auto& t : mod->tasks) {
        for (auto& s : t->body) {
            check_dcns(s.get());
        }
    }

    for (auto& proc : mod->processes) {
        for (const auto& sens : proc->sensitivity_list) {
            if (sens.edge == EdgeType::POSEDGE || sens.edge == EdgeType::NEGEDGE) {
                size_t nid = resolve_target_net_id(sens.signal_name, scope);
                if (nid != (size_t)-1 && (result.netlist[nid].type_name == "real" || result.netlist[nid].type_name == "shortreal" || result.netlist[nid].value.is_real)) {
                    throw std::runtime_error("Edge event control (posedge/negedge) illegal on real type: '" + sens.signal_name + "' per IEEE 1800-2023 6.12");
                }
            }
        }
        auto proc_copy = proc->clone();
        if (proc_copy->type == ProcessType::SEQUENTIAL && !proc_copy->sensitivity_list.empty()) {
            bool all_events = true;
            for (const auto& sens : proc_copy->sensitivity_list) {
                std::string scoped_sig = scope.empty() ? sens.signal_name : (scope + "." + sens.signal_name);
                if (result.named_event_map.find(scoped_sig) == result.named_event_map.end() &&
                    result.named_event_map.find(sens.signal_name) == result.named_event_map.end()) {
                    all_events = false;
                    break;
                }
            }
            if (all_events) {
                proc_copy->type = ProcessType::ALWAYS;
                std::vector<std::unique_ptr<StatementNode>> new_body;
                new_body.push_back(std::make_unique<EventControlStatementNode>(proc_copy->sensitivity_list[0].edge, proc_copy->sensitivity_list[0].signal_name));
                for (auto& s : proc_copy->body) {
                    new_body.push_back(std::move(s));
                }
                proc_copy->body = std::move(new_body);
                proc_copy->sensitivity_list.clear();
            }
        }
        if (proc_copy->type == ProcessType::ALWAYS && proc_copy->sensitivity_list.empty()) {
            bool has_timing = false;
            for (const auto& s : proc_copy->body) {
                if (stmt_has_timing_control(s.get())) { has_timing = true; break; }
            }
            if (!has_timing) {
                throw std::runtime_error("error: always process does not have any delay. A runtime infinite loop will occur. Elaboration failed");
            }
        }
        BoundProcess bp(scope, proc_copy.get(), 0, false);
        bp.module_wildcard_imports = mod->wildcard_imports;
        bp.module_explicit_imports = mod->explicit_imports;
        bp.pid = result.processes.size();
        if (mod->is_program) {
            bp.is_reactive = true;
            bp.is_program_process = true;
        }
        result.generated_processes.push_back(std::move(proc_copy));
        bp.proc = result.generated_processes.back().get();
        for (const auto& s : bp.proc->body) {
            if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                if (!blk->name.empty()) bp.named_blocks.push_back(blk->name);
            }
        }
        result.processes.push_back(std::move(bp));
    }

    // IEEE 1800-2023 §27: Unroll generate blocks
    for (auto& gnode : mod->generate_nodes) {
        unroll_generate_node(gnode.get(), scope, "", 0, false, debug_out);
    }
    elaborate_module_sva(result, mod, scope);

    for (auto& inst : mod->instantiations) {
        auto it = module_defs.find(inst->module_type);
        if (it == module_defs.end() || !it->second->is_interface) {
            elaborate_instantiation_node(inst.get(), scope, module_defs, debug_out);
        }
    }
    current_module = prev_module;
}

ElaborationResult Elaborator::elaborate(std::vector<std::unique_ptr<ModuleNode>>& modules,
                                       const std::string& top_module_name,
                                       std::ostream* debug_out) {
    if (debug_out) *debug_out << "[PHASE 3: Elaboration] Synthesizing Netlist Hierarchy...\n";
    result = ElaborationResult();
    alias_pairs.clear();

    for (const auto& kv : Parser::global_packages) {
        const std::string& pkg_name = kv.first;
        const auto& pkg = kv.second;

        for (const auto& ev_name : pkg->events) {
            std::string scoped_ev = pkg_name + "::" + ev_name;
            size_t ev_id = result.named_events.size();
            result.named_events.push_back({scoped_ev, (uint64_t)-1, {}});
            result.named_event_map[scoped_ev] = ev_id;
            if (result.named_event_map.find(ev_name) == result.named_event_map.end()) {
                result.named_event_map[ev_name] = ev_id;
            }
        }

        for (const auto& td : pkg->type_dimensions) {
            result.var_dimensions[td.first] = td.second;
            result.var_dimensions[pkg_name + "::" + td.first] = td.second;
        }

        for (const auto& et : pkg->enum_typedefs) {
            EnumType e;
            e.name = et.first;
            e.width = et.second->base_width;
            e.is_signed = et.second->is_signed;
            for (const auto& m : et.second->members) {
                e.members.push_back({m.first, m.second});
                result.enum_constant_map[pkg_name + "::" + m.first] = m.second;
                result.enum_constant_map[m.first] = m.second;
            }
            result.enum_types[pkg_name + "::" + et.first] = e;
            result.enum_types[et.first] = e;
        }

        for (const auto& st : pkg->struct_typedefs) {
            PackedStructType s;
            s.name = st.first;
            s.is_signed = st.second->is_signed;
            s.total_width = st.second->total_width;
            s.is_union = st.second->is_union;
            s.is_tagged = st.second->is_tagged;
            s.tag_bits = st.second->tag_bits;
            s.payload_width = st.second->payload_width;

            size_t n = st.second->members.size();
            std::vector<uint32_t> offsets(n, 0);
            uint32_t running_offset = 0;
            if (s.is_union) {
                for (size_t i = 0; i < n; ++i) {
                    offsets[i] = 0;
                }
            } else {
                for (int i = (int)n - 1; i >= 0; --i) {
                    offsets[i] = running_offset;
                    running_offset += st.second->members[i].width;
                }
                if (s.total_width == 0) {
                    s.total_width = running_offset;
                }
            }

            for (size_t i = 0; i < n; ++i) {
                const auto& mn = st.second->members[i];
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
                        const PackedStructType* inner_st = find_struct_type(mn.type_name, pkg_name);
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
                    if (!tmeta && result.var_dimensions.count(pkg_name + "::" + mn.type_name)) tmeta = &result.var_dimensions.at(pkg_name + "::" + mn.type_name);
                    if (!tmeta && result.var_dimensions.count(mn.type_name)) tmeta = &result.var_dimensions.at(mn.type_name);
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
                s.members.push_back(sm);
            }

            result.struct_types[pkg_name + "::" + st.first] = s;
            result.struct_types[st.first] = s;
        }

        for (const auto& st : pkg->simple_typedefs) {
            SimpleTypeInfo sinfo;
            sinfo.name = st.second.name;
            sinfo.base_type = st.second.base_type;
            sinfo.width = st.second.width;
            sinfo.is_signed = st.second.is_signed;
            result.simple_types[pkg_name + "::" + st.first] = sinfo;
            result.simple_types[st.first] = sinfo;
        }

        for (const auto& ut : pkg->unpacked_array_typedefs) {
            UnpackedArrayTypeInfo uinfo;
            uinfo.name = ut.second.name;
            uinfo.elem_type = ut.second.elem_type;
            uinfo.elem_width = ut.second.elem_width;
            uinfo.elem_signed = ut.second.elem_signed;
            uinfo.array_size = ut.second.array_size;
            uinfo.start_idx = ut.second.start_idx;
            uinfo.end_idx = ut.second.end_idx;
            result.unpacked_array_types[pkg_name + "::" + ut.first] = uinfo;
            result.unpacked_array_types[ut.first] = uinfo;
        }

        for (const auto& fn : pkg->functions) {
            if (fn->scope.empty()) fn->scope = pkg_name;
            if (fn->return_msb_expr && fn->return_lsb_expr) {
                try {
                    uint64_t msb = eval_const_expr(fn->return_msb_expr.get(), pkg_name);
                    uint64_t lsb = eval_const_expr(fn->return_lsb_expr.get(), pkg_name);
                    fn->return_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                } catch (...) {}
            } else if (!fn->return_type_name.empty()) {
                const VariableDimMetadata* type_meta = nullptr;
                auto scoped_td = result.var_dimensions.find(pkg_name + "::" + fn->return_type_name);
                if (scoped_td != result.var_dimensions.end()) {
                    type_meta = &scoped_td->second;
                } else {
                    auto td_it = result.var_dimensions.find(fn->return_type_name);
                    if (td_it != result.var_dimensions.end()) {
                        type_meta = &td_it->second;
                    } else {
                        type_meta = Parser::find_type_dim_metadata(pkg_name + "::" + fn->return_type_name);
                        if (!type_meta) type_meta = Parser::find_type_dim_metadata(fn->return_type_name);
                    }
                }
                if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                    uint32_t pw = 1;
                    for (const auto& d : type_meta->dimensions) pw *= (uint32_t)d.size();
                    if (pw > 0) fn->return_width = pw;
                }
            }
            for (auto& in_p : fn->inputs) {
                if (in_p.msb_expr && in_p.lsb_expr) {
                    try {
                        uint64_t msb = eval_const_expr(in_p.msb_expr.get(), pkg_name);
                        uint64_t lsb = eval_const_expr(in_p.lsb_expr.get(), pkg_name);
                        in_p.width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                    } catch (...) {}
                } else if (!in_p.type_name.empty()) {
                    const VariableDimMetadata* type_meta = nullptr;
                    auto scoped_td = result.var_dimensions.find(pkg_name + "::" + in_p.type_name);
                    if (scoped_td != result.var_dimensions.end()) {
                        type_meta = &scoped_td->second;
                    } else {
                        auto td_it = result.var_dimensions.find(in_p.type_name);
                        if (td_it != result.var_dimensions.end()) {
                            type_meta = &td_it->second;
                        } else {
                            type_meta = Parser::find_type_dim_metadata(pkg_name + "::" + in_p.type_name);
                            if (!type_meta) type_meta = Parser::find_type_dim_metadata(in_p.type_name);
                        }
                    }
                    if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                        uint32_t pw = 1;
                        for (const auto& d : type_meta->dimensions) pw *= (uint32_t)d.size();
                        if (pw > 0) in_p.width = pw;
                    }
                }
            }
            result.function_map[pkg_name + "::" + fn->name] = fn.get();
            result.function_map[fn->name] = fn.get();
        }

        for (const auto& t : pkg->tasks) {
            if (t->scope.empty()) t->scope = pkg_name;
            for (auto& p : t->ports) {
                if (p.msb_expr && p.lsb_expr) {
                    try {
                        uint64_t msb = eval_const_expr(p.msb_expr.get(), pkg_name);
                        uint64_t lsb = eval_const_expr(p.lsb_expr.get(), pkg_name);
                        p.width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                    } catch (...) {}
                } else if (!p.type_name.empty()) {
                    const VariableDimMetadata* type_meta = nullptr;
                    auto scoped_td = result.var_dimensions.find(pkg_name + "::" + p.type_name);
                    if (scoped_td != result.var_dimensions.end()) {
                        type_meta = &scoped_td->second;
                    } else {
                        auto td_it = result.var_dimensions.find(p.type_name);
                        if (td_it != result.var_dimensions.end()) {
                            type_meta = &td_it->second;
                        } else {
                            type_meta = Parser::find_type_dim_metadata(pkg_name + "::" + p.type_name);
                            if (!type_meta) type_meta = Parser::find_type_dim_metadata(p.type_name);
                        }
                    }
                    if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                        uint32_t pw = 1;
                        for (const auto& d : type_meta->dimensions) pw *= (uint32_t)d.size();
                        if (pw > 0) p.width = pw;
                    }
                }
            }
            result.task_map[pkg_name + "::" + t->name] = t.get();
            result.task_map[t->name] = t.get();
        }

        for (const auto& s : pkg->signals) {
            uint32_t w = 1;
            if (s.msb_expr && s.lsb_expr) {
                try {
                    uint64_t m = eval_const_expr(s.msb_expr.get(), pkg_name);
                    uint64_t l = eval_const_expr(s.lsb_expr.get(), pkg_name);
                    w = (m >= l) ? (m - l + 1) : (l - m + 1);
                } catch (...) {
                    w = 1;
                }
            } else if (!s.type_name.empty()) {
                const PackedStructType* st = find_struct_type(s.type_name, pkg_name);
                if (st) {
                    w = st->total_width;
                } else if (result.simple_types.count(pkg_name + "::" + s.type_name)) {
                    w = result.simple_types[pkg_name + "::" + s.type_name].width;
                } else if (result.simple_types.count(s.type_name)) {
                    w = result.simple_types[s.type_name].width;
                } else if (s.type_name == "int" || s.type_name == "integer") {
                    w = 32;
                } else if (s.type_name == "byte") {
                    w = 8;
                } else if (s.type_name == "shortint") {
                    w = 16;
                } else if (s.type_name == "longint") {
                    w = 64;
                } else {
                    const VariableDimMetadata* type_meta = nullptr;
                    auto scoped_td = result.var_dimensions.find(pkg_name + "::" + s.type_name);
                    if (scoped_td != result.var_dimensions.end()) {
                        type_meta = &scoped_td->second;
                    } else {
                        auto td_it = result.var_dimensions.find(s.type_name);
                        if (td_it != result.var_dimensions.end()) {
                            type_meta = &td_it->second;
                        } else {
                            type_meta = Parser::find_type_dim_metadata(pkg_name + "::" + s.type_name);
                            if (!type_meta) type_meta = Parser::find_type_dim_metadata(s.type_name);
                        }
                    }
                    if (type_meta && !type_meta->dimensions.empty() && type_meta->unpacked_dims == 0) {
                        uint32_t pw = 1;
                        for (const auto& d : type_meta->dimensions) pw *= (uint32_t)d.size();
                        if (pw > 0) w = pw;
                    }
                }
            }
            size_t sid = get_or_create_net(pkg_name + "::" + s.name, w, s.is_signed, s.net_kind);
            result.netlist[sid].type_name = s.type_name;
            result.net_map[pkg_name + "." + s.name] = sid;

            if (s.is_class_handle) {
                result.class_handle_names.insert(pkg_name + "::" + s.name);
                result.class_handle_names.insert(pkg_name + "." + s.name);
                result.var_to_class_type[pkg_name + "::" + s.name] = s.class_type_name;
                result.var_to_class_type[pkg_name + "." + s.name] = s.class_type_name;
                result.netlist[sid].is_class_handle = true;
                result.netlist[sid].type_name = s.class_type_name;
                if (s.default_value && dynamic_cast<ClassNewNode*>(s.default_value.get())) {
                    result.initial_class_handles.push_back({sid, s.class_type_name});
                }
            }

            if (!s.type_name.empty()) {
                result.var_to_struct_type[pkg_name + "::" + s.name] = s.type_name;
                result.var_to_struct_type[pkg_name + "." + s.name] = s.type_name;
            }

            if (s.is_dynamic_array) {
                std::string da_scope1 = pkg_name + "::" + s.name;
                std::string da_scope2 = pkg_name + "." + s.name;
                bool is_real = (s.type_name == "real" || s.type_name == "shortreal");
                bool is_4st = (!is_real && s.type_name != "bit" && s.type_name != "byte" && s.type_name != "shortint" && s.type_name != "int" && s.type_name != "longint");
                auto dao = DynamicArrayObject(da_scope1, w, s.is_signed);
                dao.is_four_state = is_4st;
                dao.is_real = is_real;
                if (s.default_value) {
                    if (auto new_arr = dynamic_cast<NewArrayNode*>(s.default_value.get())) {
                        uint64_t sz = eval_const_expr(new_arr->size_expr.get(), pkg_name);
                        dao.allocate((size_t)sz);
                        if (new_arr->copy_source_expr) {
                            if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                                for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                    dao.set_elem(i, eval_const_logic_val(uc->elements[i].get(), pkg_name));
                                }
                            } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                                for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                    dao.set_elem(i, eval_const_logic_val(cat->elements[i].get(), pkg_name));
                                }
                            } else {
                                try {
                                    LogicVal init_val = eval_const_logic_val(new_arr->copy_source_expr.get(), pkg_name);
                                    for (size_t i = 0; i < (size_t)sz; ++i) {
                                        dao.set_elem(i, init_val);
                                    }
                                } catch (...) {}
                            }
                        }
                    }
                }
                result.dynamic_array_map[da_scope1] = dao;
                result.dynamic_array_map[da_scope2] = std::move(dao);
            }

            if (s.default_value) {
                try {
                    LogicVal iv = eval_const_logic_val(s.default_value.get(), pkg_name);
                    if (iv.width != w) iv = LogicOps::cast_width(iv, w, s.is_signed);
                    result.netlist[sid].value = iv;
                    result.netlist[sid].prev_value = iv;
                } catch (...) {}
            }
        }

        std::string pkg_tu = !pkg->time_unit.empty() ? pkg->time_unit : (!Parser::global_timeunit_val.empty() ? Parser::global_timeunit_val : Lexer::global_time_unit_str);
        std::string pkg_tp = !pkg->time_precision.empty() ? pkg->time_precision : (!Parser::global_timeprec_val.empty() ? Parser::global_timeprec_val : Lexer::global_time_precision_str);
        result.timescale_map[pkg_name] = {pkg_tu, pkg_tp};

        for (const auto& cls : pkg->classes) {
            result.class_defs[pkg_name + "::" + cls->name] = cls.get();
            result.class_defs[cls->name] = cls.get();
            std::string c_tu = !cls->time_unit.empty() ? cls->time_unit : pkg_tu;
            std::string c_tp = !cls->time_precision.empty() ? cls->time_precision : pkg_tp;
            result.timescale_map[pkg_name + "::" + cls->name] = {c_tu, c_tp};
            result.timescale_map[cls->name] = {c_tu, c_tp};
        }

        for (const auto& dpi : pkg->dpi_imports) {
            result.dpi_import_map[pkg_name + "::" + dpi->sv_name] = dpi.get();
            result.dpi_import_map[dpi->sv_name] = dpi.get();
        }

        for (const auto& exp : pkg->dpi_exports) {
            result.dpi_export_map[pkg_name + "::" + exp->c_name] = exp.get();
            result.dpi_export_map[exp->c_name] = exp.get();
        }

        for (const auto& p : pkg->parameters) {
            LogicVal lval;
            const VariableDimMetadata* p_vdm = nullptr;
            if (result.var_dimensions.count(pkg_name + "::" + p.name)) p_vdm = &result.var_dimensions.at(pkg_name + "::" + p.name);
            if (p_vdm && !p_vdm->dimensions.empty() && !p.type_name.empty() && p_vdm->dimensions[0].left < p_vdm->dimensions[0].right) {
                uint32_t elem_w = resolve_type_width(p.type_name);
                if (const PackedStructType* pst_p = find_struct_type(p.type_name, pkg_name)) {
                    if (pst_p->total_width > 0) elem_w = pst_p->total_width;
                }
                if (p_vdm->dimensions.size() > 1) {
                    for (size_t di = 1; di < p_vdm->dimensions.size(); ++di) {
                        elem_w *= (uint32_t)p_vdm->dimensions[di].size();
                    }
                }
                int64_t d_left = p_vdm->dimensions[0].left;
                int64_t d_right = p_vdm->dimensions[0].right;
                uint32_t N = (uint32_t)(std::abs(d_left - d_right) + 1);
                if (auto ucat = dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                    if (elem_w > 0 && N > 0 && ucat->elements.size() == N) {
                        lval = LogicVal(N * elem_w, 0, 0);
                        for (uint32_t k = 0; k < N; ++k) {
                            LogicVal ev = eval_const_logic_val(ucat->elements[k].get(), pkg_name, p.type_name);
                            ev = LogicOps::cast_width(ev, elem_w, false);
                            lval.deposit_slice((N - 1 - k) * elem_w, elem_w, ev);
                        }
                    }
                }
                if (lval.width == 0) lval = eval_const_logic_val(p.default_expr.get(), pkg_name, p.type_name);
            } else {
                lval = eval_const_logic_val(p.default_expr.get(), pkg_name, p.type_name);
            }
            result.param_val_map[pkg_name + "::" + p.name] = lval;
            result.param_val_map[pkg_name + "." + p.name] = lval;
            result.param_val_map[p.name] = lval;
            if (!p.type_name.empty()) {
                result.var_to_enum_type[pkg_name + "::" + p.name] = p.type_name;
                result.var_to_enum_type[pkg_name + "." + p.name] = p.type_name;
                result.var_to_enum_type[p.name] = p.type_name;
            }
            result.param_map[pkg_name + "::" + p.name] = lval.aval;
            result.param_map[pkg_name + "." + p.name] = lval.aval;
            result.param_map[p.name] = lval.aval;
            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                for (const auto& elem : ucat->elements) {
                    if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                        if (!pm->member_name.empty() && pm->member_name != "default") {
                            LogicVal m_val = eval_const_logic_val(pm->value.get(), pkg_name);
                            result.param_val_map[pkg_name + "::" + p.name + "." + pm->member_name] = m_val;
                            result.param_val_map[pkg_name + "." + p.name + "." + pm->member_name] = m_val;
                            result.param_val_map[p.name + "." + pm->member_name] = m_val;
                            result.param_val_map["cva6_config_pkg::cva6_cfg." + pm->member_name] = m_val;
                            result.param_val_map["cva6_config_pkg.cva6_cfg." + pm->member_name] = m_val;
                            result.param_map[pkg_name + "::" + p.name + "." + pm->member_name] = m_val.aval;
                            result.param_map[pkg_name + "." + p.name + "." + pm->member_name] = m_val.aval;
                            result.param_map[p.name + "." + pm->member_name] = m_val.aval;
                            result.param_map["cva6_config_pkg::cva6_cfg." + pm->member_name] = m_val.aval;
                            result.param_map["cva6_config_pkg.cva6_cfg." + pm->member_name] = m_val.aval;
                        }
                    }
                }
            }
            if (!p.type_name.empty()) {
                result.var_to_struct_type[pkg_name + "::" + p.name] = p.type_name;
                result.var_to_struct_type[pkg_name + "." + p.name] = p.type_name;
                result.var_to_struct_type[p.name] = p.type_name;
                const PackedStructType* st_param = find_struct_type(p.type_name, pkg_name);
                if (st_param) {
                    for (const auto& sm : st_param->members) {
                        if (!result.param_val_map.count(pkg_name + "::" + p.name + "." + sm.name)) {
                            LogicVal sm_val = lval.extract_slice(sm.offset, sm.width);
                            result.param_val_map[pkg_name + "::" + p.name + "." + sm.name] = sm_val;
                            result.param_val_map[pkg_name + "." + p.name + "." + sm.name] = sm_val;
                            result.param_val_map[p.name + "." + sm.name] = sm_val;
                            result.param_map[pkg_name + "::" + p.name + "." + sm.name] = sm_val.aval;
                            result.param_map[pkg_name + "." + p.name + "." + sm.name] = sm_val.aval;
                            result.param_map[p.name + "." + sm.name] = sm_val.aval;
                        }
                    }
                }
            }
        }
        for (const auto& p : pkg->param_constants) {
            if (result.param_map.find(pkg_name + "::" + p.first) == result.param_map.end()) {
                result.param_map[pkg_name + "::" + p.first] = p.second;
            }
            if (result.param_map.find(p.first) == result.param_map.end()) {
                result.param_map[p.first] = p.second;
            }
            if (result.param_val_map.find(pkg_name + "::" + p.first) == result.param_val_map.end()) {
                result.param_val_map[pkg_name + "::" + p.first] = LogicVal::make_known(32, p.second);
            }
            if (result.param_val_map.find(p.first) == result.param_val_map.end()) {
                result.param_val_map[p.first] = LogicVal::make_known(32, p.second);
            }
        }
    }

    // Multi-pass fixed-point resolution for cross-package localparams (e.g. ariane_axi_soc::IdWidthSlave)
    for (int pkg_pass = 0; pkg_pass < 3; ++pkg_pass) {
        for (const auto& kv : Parser::global_packages) {
            const std::string& pkg_name = kv.first;
            const auto& pkg = kv.second;
            for (const auto& p : pkg->parameters) {
                if (!p.default_expr || p.type_name == "type") continue;
                LogicVal lval;
                const VariableDimMetadata* p_vdm = nullptr;
                if (result.var_dimensions.count(pkg_name + "::" + p.name)) p_vdm = &result.var_dimensions.at(pkg_name + "::" + p.name);
                if (p_vdm && !p_vdm->dimensions.empty() && !p.type_name.empty() && p_vdm->dimensions[0].left < p_vdm->dimensions[0].right) {
                    uint32_t elem_w = resolve_type_width(p.type_name);
                    if (const PackedStructType* pst_p = find_struct_type(p.type_name, pkg_name)) {
                        if (pst_p->total_width > 0) elem_w = pst_p->total_width;
                    }
                    if (p_vdm->dimensions.size() > 1) {
                        for (size_t di = 1; di < p_vdm->dimensions.size(); ++di) {
                            elem_w *= (uint32_t)p_vdm->dimensions[di].size();
                        }
                    }
                    int64_t d_left = p_vdm->dimensions[0].left;
                    int64_t d_right = p_vdm->dimensions[0].right;
                    uint32_t N = (uint32_t)(std::abs(d_left - d_right) + 1);
                    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                        if (elem_w > 0 && N > 0 && ucat->elements.size() == N) {
                            lval = LogicVal(N * elem_w, 0, 0);
                            for (uint32_t k = 0; k < N; ++k) {
                                LogicVal ev = eval_const_logic_val(ucat->elements[k].get(), pkg_name, p.type_name);
                                ev = LogicOps::cast_width(ev, elem_w, false);
                                lval.deposit_slice((N - 1 - k) * elem_w, elem_w, ev);
                            }
                        }
                    }
                    if (lval.width == 0) lval = eval_const_logic_val(p.default_expr.get(), pkg_name, p.type_name);
                } else {
                    lval = eval_const_logic_val(p.default_expr.get(), pkg_name, p.type_name);
                }
                if (lval.aval == 0 && p.type_name.empty() && !dynamic_cast<UnpackedConcatNode*>(p.default_expr.get())) {
                    try {
                        uint64_t ev = eval_const_expr(p.default_expr.get(), pkg_name);
                        if (ev != 0) lval = LogicVal::make_known(32, ev);
                    } catch (...) {}
                }
                result.param_val_map[pkg_name + "::" + p.name] = lval;
                result.param_val_map[pkg_name + "." + p.name] = lval;
                result.param_map[pkg_name + "::" + p.name] = lval.aval;
                result.param_map[pkg_name + "." + p.name] = lval.aval;
            }
        }
    }

    std::string unit_tu = !Parser::global_timeunit_val.empty() ? Parser::global_timeunit_val : Lexer::global_time_unit_str;
    std::string unit_tp = !Parser::global_timeprec_val.empty() ? Parser::global_timeprec_val : Lexer::global_time_precision_str;
    result.timescale_map["$unit"] = {unit_tu, unit_tp};
    result.timescale_map[""] = {unit_tu, unit_tp};

    for (auto& mod : modules) {
        for (auto& cls : mod->classes) {
            result.class_defs[cls->name] = cls.get();
            std::string c_tu = !cls->time_unit.empty() ? cls->time_unit : (!mod->timeunit_val.empty() ? mod->timeunit_val : unit_tu);
            std::string c_tp = !cls->time_precision.empty() ? cls->time_precision : unit_tp;
            result.timescale_map[cls->name] = {c_tu, c_tp};
            result.timescale_map[mod->name + "." + cls->name] = {c_tu, c_tp};
        }
        for (auto& cg : mod->covergroups) {
            result.covergroup_defs[cg->name] = cg.get();
        }
        for (auto& dpi : mod->dpi_imports) {
            result.dpi_import_map[dpi->sv_name] = dpi.get();
        }
    }

    for (const auto& gc : Parser::global_classes) {
        if (result.class_defs.find(gc->name) == result.class_defs.end()) {
            result.class_defs[gc->name] = gc.get();
        }
        std::string c_tu = !gc->time_unit.empty() ? gc->time_unit : unit_tu;
        std::string c_tp = !gc->time_precision.empty() ? gc->time_precision : unit_tp;
        result.timescale_map[gc->name] = {c_tu, c_tp};
    }

    for (const auto& gt : Parser::global_tasks) {
        if (gt->scope.empty()) gt->scope = "$unit";
        result.timescale_map[gt->name] = {unit_tu, unit_tp};
    }

    uint64_t min_prec = 0;
    for (const auto& kv : result.timescale_map) {
        if (!kv.second.second.empty()) {
            uint64_t p_fs = Lexer::parse_time_fs(kv.second.second);
            if (p_fs > 0 && (min_prec == 0 || p_fs < min_prec)) {
                min_prec = p_fs;
            }
        }
    }
    if (min_prec > 0) {
        result.global_prec_fs = min_prec;
    } else {
        result.global_prec_fs = 1000000ULL;
    }

    for (const auto& fn : Parser::global_functions) {
        result.function_map[fn->name] = fn.get();
        result.function_map["$root." + fn->name] = fn.get();
        result.function_map["$unit::" + fn->name] = fn.get();
        result.function_map["$unit_" + std::to_string(fn->compilation_unit_id) + "::" + fn->name] = fn.get();
    }

    for (const auto& t : Parser::global_tasks) {
        result.task_map[t->name] = t.get();
        result.task_map["$root." + t->name] = t.get();
        result.task_map["$unit::" + t->name] = t.get();
        result.task_map["$unit_" + std::to_string(t->compilation_unit_id) + "::" + t->name] = t.get();
    }

    for (const auto& kv : Parser::cu_parameters) {
        size_t cu_id = kv.first;
        std::string cu_prefix = "$unit_" + std::to_string(cu_id);
        for (const auto& p : kv.second) {
            LogicVal lval;
            if (p.default_expr) {
                lval = eval_const_logic_val(p.default_expr.get(), cu_prefix);
            }
            uint64_t val = lval.aval;
            result.param_map[cu_prefix + "::" + p.name] = val;
            result.param_map[cu_prefix + "." + p.name] = val;
            result.param_val_map[cu_prefix + "::" + p.name] = lval;
            result.param_val_map[cu_prefix + "." + p.name] = lval;
            result.param_map["$unit::" + p.name] = val;
            result.param_map["$unit." + p.name] = val;
            result.param_val_map["$unit::" + p.name] = lval;
            result.param_val_map["$unit." + p.name] = lval;
        }
    }
    for (const auto& kv : Parser::cu_signals) {
        size_t cu_id = kv.first;
        std::string cu_prefix = "$unit_" + std::to_string(cu_id);
        for (const auto& s : kv.second) {
            uint32_t w = s.width;
            if (!s.type_name.empty()) {
                const PackedStructType* st = find_struct_type(s.type_name, cu_prefix);
                if (!st) st = find_struct_type(s.type_name, "");
                if (st) {
                    w = st->total_width;
                } else if (result.simple_types.count(cu_prefix + "::" + s.type_name)) {
                    w = result.simple_types[cu_prefix + "::" + s.type_name].width;
                } else if (result.simple_types.count(s.type_name)) {
                    w = result.simple_types[s.type_name].width;
                }
            }
            std::string net_name = cu_prefix + "." + s.name;
            size_t nid = get_or_create_net(net_name, w, s.is_signed, s.net_kind);
            result.netlist[nid].type_name = s.type_name;
            result.net_map[cu_prefix + "::" + s.name] = nid;
            result.net_map[cu_prefix + "." + s.name] = nid;
            result.net_map["$unit::" + s.name] = nid;
            result.net_map["$unit." + s.name] = nid;
            result.net_map[s.name] = nid;
            if (!s.type_name.empty()) {
                result.var_to_struct_type[cu_prefix + "::" + s.name] = s.type_name;
                result.var_to_struct_type[cu_prefix + "." + s.name] = s.type_name;
                result.var_to_struct_type["$unit::" + s.name] = s.type_name;
                result.var_to_struct_type["$unit." + s.name] = s.type_name;
                result.var_to_struct_type[s.name] = s.type_name;
                result.var_to_struct_type[net_name] = s.type_name;
            }
        }
    }

    // Check forward class declarations (§6.18)
    // 1. Packages
    for (const auto& pkg_pair : Parser::global_packages) {
        const auto& pkg = pkg_pair.second;
        for (const auto& fc : pkg->forward_classes) {
            if (fc == "process" || fc == "semaphore" || fc == "mailbox") continue;
            auto it = pkg->class_map.find(fc);
            const ClassNode* target_node = (it != pkg->class_map.end()) ? it->second : nullptr;
            if (!target_node) {
                auto it2 = result.class_defs.find(pkg->name + "::" + fc);
                if (it2 != result.class_defs.end()) target_node = it2->second;
                else {
                    auto it3 = result.class_defs.find(fc);
                    if (it3 != result.class_defs.end()) target_node = it3->second;
                }
            }
            if (!target_node) {
                throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + fc + "' was declared but never defined per IEEE 1800-2023 §6.18");
            }
            if (target_node->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + fc + "' was declared as 'typedef class' but defined as an interface class per IEEE 1800-2023 §6.18");
            }
        }
        for (const auto& ifc : pkg->forward_interface_classes) {
            auto it = pkg->class_map.find(ifc);
            const ClassNode* target_node = (it != pkg->class_map.end()) ? it->second : nullptr;
            if (!target_node) {
                auto it2 = result.class_defs.find(pkg->name + "::" + ifc);
                if (it2 != result.class_defs.end()) target_node = it2->second;
                else {
                    auto it3 = result.class_defs.find(ifc);
                    if (it3 != result.class_defs.end()) target_node = it3->second;
                }
            }
            if (!target_node) {
                throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + ifc + "' was declared but never defined per IEEE 1800-2023 §6.18");
            }
            if (!target_node->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + ifc + "' was declared as 'typedef interface class' but defined as a regular class per IEEE 1800-2023 §6.18");
            }
        }
    }

    // 2. Modules
    for (const auto& mod : modules) {
        for (const auto& fc : mod->forward_classes) {
            if (fc == "process" || fc == "semaphore" || fc == "mailbox") continue;
            auto it = mod->class_map.find(fc);
            const ClassNode* target_node = (it != mod->class_map.end()) ? it->second : nullptr;
            if (!target_node) {
                auto it2 = result.class_defs.find(fc);
                if (it2 != result.class_defs.end()) target_node = it2->second;
            }
            if (!target_node) {
                throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + fc + "' was declared but never defined per IEEE 1800-2023 §6.18");
            }
            if (target_node->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + fc + "' was declared as 'typedef class' but defined as an interface class per IEEE 1800-2023 §6.18");
            }
        }
        for (const auto& ifc : mod->forward_interface_classes) {
            auto it = mod->class_map.find(ifc);
            const ClassNode* target_node = (it != mod->class_map.end()) ? it->second : nullptr;
            if (!target_node) {
                auto it2 = result.class_defs.find(ifc);
                if (it2 != result.class_defs.end()) target_node = it2->second;
            }
            if (!target_node) {
                throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + ifc + "' was declared but never defined per IEEE 1800-2023 §6.18");
            }
            if (!target_node->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + ifc + "' was declared as 'typedef interface class' but defined as a regular class per IEEE 1800-2023 §6.18");
            }
        }
    }

    // 3. Global $unit
    for (const auto& fc : Parser::global_forward_classes) {
        if (fc == "process" || fc == "semaphore" || fc == "mailbox") continue;
        auto it = result.class_defs.find(fc);
        if (it == result.class_defs.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + fc + "' was declared but never defined per IEEE 1800-2023 §6.18");
        }
        if (it->second->is_interface_class) {
            throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + fc + "' was declared as 'typedef class' but defined as an interface class per IEEE 1800-2023 §6.18");
        }
    }
    for (const auto& ifc : Parser::global_forward_interface_classes) {
        auto it = result.class_defs.find(ifc);
        if (it == result.class_defs.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Unresolved forward class declaration: '" + ifc + "' was declared but never defined per IEEE 1800-2023 §6.18");
        }
        if (!it->second->is_interface_class) {
            throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + ifc + "' was declared as 'typedef interface class' but defined as a regular class per IEEE 1800-2023 §6.18");
        }
    }

    // 4. Module name collision check
    for (const auto& mod : modules) {
        if (Parser::global_forward_classes.count(mod->name) ||
            Parser::global_forward_interface_classes.count(mod->name)) {
            throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + mod->name + "' was declared as 'typedef class' but subsequently defined as a module per IEEE 1800-2023 §6.18");
        }
        for (const auto& m2 : modules) {
            if (m2->forward_classes.count(mod->name) || m2->forward_interface_classes.count(mod->name)) {
                throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + mod->name + "' was declared as 'typedef class' but subsequently defined as a module per IEEE 1800-2023 §6.18");
            }
        }
    }

    // 1. Resolve base classes and interface inheritance / implementations
    for (auto& kv : result.class_defs) {
        ClassNode* cls = const_cast<ClassNode*>(kv.second);

        // Validation: if cls is an interface class, it cannot have base_class_name
        if (cls->is_interface_class && !cls->base_class_name.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + cls->name + "' cannot extend a non-interface class per IEEE 1800-2023 section 8.26");
        }

        // Base class for normal classes
        if (!cls->base_class_name.empty()) {
            std::string actual_base_name = cls->base_class_name;
            for (const auto& m : modules) {
                auto it_td = m->simple_typedefs.find(actual_base_name);
                if (it_td != m->simple_typedefs.end()) {
                    actual_base_name = it_td->second.base_type;
                    break;
                }
            }
            if (actual_base_name == cls->base_class_name) {
                for (const auto& kv_pkg : Parser::global_packages) {
                    auto it_td = kv_pkg.second->simple_typedefs.find(actual_base_name);
                    if (it_td != kv_pkg.second->simple_typedefs.end()) {
                        actual_base_name = it_td->second.base_type;
                        break;
                    }
                }
            }
            auto it = result.class_defs.find(actual_base_name);
            if (it == result.class_defs.end()) {
                // Check if actual_base_name is a type parameter of cls
                bool is_type_param = false;
                for (const auto& tp : cls->parameters) {
                    if (tp.name == actual_base_name) {
                        is_type_param = true;
                        if (tp.default_expr) {
                            if (auto id_expr = dynamic_cast<IdentifierNode*>(tp.default_expr.get())) {
                                std::string def_t = id_expr->name;
                                auto it_def = result.class_defs.find(def_t);
                                if (it_def != result.class_defs.end()) {
                                    cls->base_class = const_cast<ClassNode*>(it_def->second);
                                }
                            }
                        }
                        break;
                    }
                }
                if (!is_type_param && !cls->base_class) {
                    throw std::runtime_error("Class '" + cls->name + "' extends unknown base class '" + cls->base_class_name + "'");
                }
            } else {
                cls->base_class = const_cast<ClassNode*>(it->second);
            }
            if (cls->base_class->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' cannot extend interface class '" + cls->base_class_name + "' per IEEE 1800-2023 section 8.26 (use 'implements')");
            }

            const ClassNode* cur = cls->base_class;
            while (cur) {
                if (cur == cls) {
                    throw std::runtime_error("Circular inheritance detected for class '" + cls->name + "'");
                }
                cur = cur->base_class;
            }
        }

        // Extended interfaces for interface classes
        for (const auto& parent_iface_name : cls->extended_interfaces) {
            std::string base_iface_name = parent_iface_name;
            auto hpos = base_iface_name.find('#');
            if (hpos != std::string::npos) base_iface_name = base_iface_name.substr(0, hpos);
            auto it = result.class_defs.find(base_iface_name);
            if (it == result.class_defs.end()) {
                throw std::runtime_error("Interface class '" + cls->name + "' extends unknown interface class '" + parent_iface_name + "'");
            }
            if (!it->second->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + cls->name + "' cannot extend non-interface class '" + parent_iface_name + "' per IEEE 1800-2023 section 8.26");
            }
        }

        // Implemented interfaces for normal classes
        for (const auto& iface_name : cls->implemented_interfaces) {
            std::string base_if_name = iface_name;
            auto hpos = base_if_name.find('#');
            if (hpos != std::string::npos) base_if_name = base_if_name.substr(0, hpos);
            auto it = result.class_defs.find(base_if_name);
            if (it == result.class_defs.end()) {
                throw std::runtime_error("Class '" + cls->name + "' implements unknown interface class '" + iface_name + "'");
            }
            if (!it->second->is_interface_class) {
                throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' cannot implement non-interface class '" + iface_name + "' per IEEE 1800-2023 section 8.26");
            }
        }
    }

    // 2. Compute transitive closure of extended/implemented interfaces
    std::unordered_set<ClassNode*> visited_iface_closure;
    std::function<void(ClassNode*, std::unordered_set<ClassNode*>&)> compute_iface_closure = [&](ClassNode* iface, std::unordered_set<ClassNode*>& active_path) {
        if (!iface) return;
        if (active_path.count(iface)) {
            throw std::runtime_error("Circular interface extension detected for interface class '" + iface->name + "'");
        }
        if (visited_iface_closure.count(iface)) return;
        active_path.insert(iface);
        iface->all_implemented_interfaces.insert(iface->name);
        for (const auto& parent_name : iface->extended_interfaces) {
            std::string base_pname = parent_name;
            auto hpos = base_pname.find('#');
            if (hpos != std::string::npos) base_pname = base_pname.substr(0, hpos);
            auto pit = result.class_defs.find(base_pname);
            if (pit != result.class_defs.end()) {
                ClassNode* pcls = const_cast<ClassNode*>(pit->second);
                compute_iface_closure(pcls, active_path);
                for (const auto& ancestor : pcls->all_implemented_interfaces) {
                    iface->all_implemented_interfaces.insert(ancestor);
                }
            }
        }
        active_path.erase(iface);
        visited_iface_closure.insert(iface);
    };

    for (auto& kv : result.class_defs) {
        ClassNode* cls = const_cast<ClassNode*>(kv.second);
        if (cls->is_interface_class) {
            std::unordered_set<ClassNode*> active_path;
            compute_iface_closure(cls, active_path);
        }
    }

    // For normal classes: collect all implemented interfaces
    std::function<void(ClassNode*)> compute_class_implements = [&](ClassNode* cls) {
        if (!cls) return;
        if (cls->base_class) {
            compute_class_implements(cls->base_class);
            for (const auto& iface : cls->base_class->all_implemented_interfaces) {
                cls->all_implemented_interfaces.insert(iface);
            }
        }
        for (const auto& iface_name : cls->implemented_interfaces) {
            std::string base_if_name = iface_name;
            auto hpos = base_if_name.find('#');
            if (hpos != std::string::npos) base_if_name = base_if_name.substr(0, hpos);
            auto it = result.class_defs.find(base_if_name);
            if (it != result.class_defs.end()) {
                ClassNode* iface_cls = const_cast<ClassNode*>(it->second);
                for (const auto& anc : iface_cls->all_implemented_interfaces) {
                    cls->all_implemented_interfaces.insert(anc);
                }
            }
        }
    };

    for (auto& kv : result.class_defs) {
        ClassNode* cls = const_cast<ClassNode*>(kv.second);
        if (!cls->is_interface_class) {
            compute_class_implements(cls);
        }
    }

    // 3. Verify that concrete classes implement all pure virtual methods of implemented interfaces
    for (auto& kv : result.class_defs) {
        ClassNode* cls = const_cast<ClassNode*>(kv.second);
        if (cls->is_interface_class || cls->is_abstract) continue;

        for (const auto& iface_name : cls->all_implemented_interfaces) {
            auto it = result.class_defs.find(iface_name);
            if (it == result.class_defs.end()) continue;
            const ClassNode* iface = it->second;

            // Check pure virtual functions
            for (const auto& ifn : iface->functions) {
                if (ifn->is_pure) {
                    FunctionNode* impl = cls->find_function(ifn->name);
                    if (!impl || impl->is_pure) {
                        throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' fails to implement pure virtual method '" + ifn->name + "' from interface class '" + iface_name + "' per IEEE 1800-2023 section 8.26");
                    }
                    if (impl->inputs.size() != ifn->inputs.size()) {
                        throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' method '" + ifn->name + "' argument count mismatch with interface class '" + iface_name + "' per IEEE 1800-2023 section 8.26");
                    }
                }
            }

            // Check pure virtual tasks
            for (const auto& itk : iface->tasks) {
                if (itk->is_pure) {
                    TaskNode* impl = cls->find_task(itk->name);
                    if (!impl || impl->is_pure) {
                        throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' fails to implement pure virtual method '" + itk->name + "' from interface class '" + iface_name + "' per IEEE 1800-2023 section 8.26");
                    }
                    if (impl->ports.size() != itk->ports.size()) {
                        throw std::runtime_error("[CAS-DTINPCIL] Class '" + cls->name + "' method '" + itk->name + "' argument count mismatch with interface class '" + iface_name + "' per IEEE 1800-2023 section 8.26");
                    }
                }
            }
        }

        // Check pure virtual methods inherited from ancestor abstract classes (§8.21)
        if (!cls->is_abstract) {
            const ClassNode* cur_base = cls->base_class;
            while (cur_base) {
                for (const auto& bfn : cur_base->functions) {
                    if (bfn->is_pure) {
                        FunctionNode* impl = cls->find_function(bfn->name);
                        if (!impl || impl->is_pure) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' fails to implement pure virtual method '" + bfn->name + "' from abstract class '" + cur_base->name + "' per IEEE 1800-2023 section 8.21");
                        }
                        if (impl->inputs.size() != bfn->inputs.size()) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' method '" + bfn->name + "' argument count mismatch with abstract class '" + cur_base->name + "' per IEEE 1800-2023 section 8.21");
                        }
                    }
                }
                for (const auto& btk : cur_base->tasks) {
                    if (btk->is_pure) {
                        TaskNode* impl = cls->find_task(btk->name);
                        if (!impl || impl->is_pure) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' fails to implement pure virtual method '" + btk->name + "' from abstract class '" + cur_base->name + "' per IEEE 1800-2023 section 8.21");
                        }
                        if (impl->ports.size() != btk->ports.size()) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' method '" + btk->name + "' argument count mismatch with abstract class '" + cur_base->name + "' per IEEE 1800-2023 section 8.21");
                        }
                    }
                }
                cur_base = cur_base->base_class;
            }

            for (const auto& fn : cls->functions) {
                if (fn->is_extern && !fn->has_body) {
                    throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' has unimplemented extern method '" + fn->name + "' per IEEE 1800-2023 section 8.24");
                }
            }
            for (const auto& tk : cls->tasks) {
                if (tk->is_extern && !tk->has_body) {
                    throw std::runtime_error("[CAS-DTINPCIL] Concrete class '" + cls->name + "' has unimplemented extern task '" + tk->name + "' per IEEE 1800-2023 section 8.24");
                }
            }
        }
    }

    std::unordered_set<ClassNode*> visited_classes;
    std::function<void(ClassNode*)> build_vtable = [&](ClassNode* cls) {
        if (!cls || visited_classes.count(cls)) return;
        if (cls->base_class) {
            build_vtable(cls->base_class);
            cls->virtual_method_names = cls->base_class->virtual_method_names;
            cls->vtable_functions = cls->base_class->vtable_functions;
            cls->vtable_tasks = cls->base_class->vtable_tasks;
        }
        // Inherit virtual method names from implemented interfaces
        for (const auto& iface_name : cls->all_implemented_interfaces) {
            auto it = result.class_defs.find(iface_name);
            if (it != result.class_defs.end()) {
                const ClassNode* iface = it->second;
                for (const auto& fn : iface->functions) {
                    cls->virtual_method_names.insert(fn->name);
                }
                for (const auto& t : iface->tasks) {
                    cls->virtual_method_names.insert(t->name);
                }
            }
        }
        for (auto& fn : cls->functions) {
            if (fn->is_virtual || cls->virtual_method_names.count(fn->name)) {
                cls->virtual_method_names.insert(fn->name);
                cls->vtable_functions[fn->name] = fn.get();
                fn->is_virtual = true;
            }
        }
        for (auto& t : cls->tasks) {
            if (t->is_virtual || cls->virtual_method_names.count(t->name)) {
                cls->virtual_method_names.insert(t->name);
                cls->vtable_tasks[t->name] = t.get();
                t->is_virtual = true;
            }
        }
        visited_classes.insert(cls);
    };

    for (auto& kv : result.class_defs) {
        build_vtable(const_cast<ClassNode*>(kv.second));
    }

    auto find_class_node = [&](const std::string& name) -> ClassNode* {
        std::string base_name = name;
        auto hpos = base_name.find('#');
        if (hpos != std::string::npos) base_name = base_name.substr(0, hpos);
        auto it = Parser::class_map.find(base_name);
        if (it != Parser::class_map.end()) return it->second.get();
        for (const auto& mod : modules) {
            auto mit = mod->class_map.find(base_name);
            if (mit != mod->class_map.end()) return mit->second;
        }
        return nullptr;
    };

    std::vector<ClassNode*> all_check_classes;
    for (const auto& cls_pair : Parser::class_map) {
        if (cls_pair.second) all_check_classes.push_back(cls_pair.second.get());
    }
    for (const auto& mod : modules) {
        for (const auto& kv : mod->class_map) {
            if (kv.second) all_check_classes.push_back(kv.second);
        }
    }

    for (ClassNode* cls : all_check_classes) {
        if (!cls) continue;
        for (const auto& cb : cls->constraints) {
            if (cb->is_extern && !cb->has_body) {
                throw std::runtime_error("External constraint '" + cb->name + "' has no out-of-block definition per IEEE 1800-2023 18.5.1");
            }
        }
        if (!cls->is_abstract && cls->base_class) {
            ClassNode* bcls = cls->base_class;
            while (bcls) {
                for (const auto& bcb : bcls->constraints) {
                    if (bcb->is_pure) {
                        bool implemented = false;
                        for (const auto& ccb : cls->constraints) {
                            if (ccb->name == bcb->name && ccb->has_body) { implemented = true; break; }
                        }
                        if (!implemented) {
                            throw std::runtime_error("Concrete class '" + cls->name + "' missing implementation of pure constraint '" + bcb->name + "' per IEEE 1800-2023 18.5.2");
                        }
                    }
                }
                bcls = bcls->base_class;
            }
        }
        if (cls->implemented_interfaces.size() > 1) {
            struct MethodSig {
                std::string ret_type;
                uint32_t ret_width;
                bool ret_signed;
                size_t num_inputs;
            };
            std::unordered_map<std::string, MethodSig> iface_methods;
            for (const auto& if_name : cls->implemented_interfaces) {
                ClassNode* if_node = find_class_node(if_name);
                if (if_node) {
                    for (const auto& fn : if_node->functions) {
                        if (iface_methods.count(fn->name)) {
                            auto prev = iface_methods[fn->name];
                            if (prev.ret_type != fn->return_type_name || prev.ret_width != fn->return_width ||
                                prev.ret_signed != fn->return_signed || prev.num_inputs != fn->inputs.size()) {
                                throw std::runtime_error("Unresolved interface class method name conflict: '" + fn->name + "' per IEEE 1800-2023 8.26.6.1");
                            }
                        } else {
                            iface_methods[fn->name] = {fn->return_type_name, fn->return_width, fn->return_signed, fn->inputs.size()};
                        }
                    }
                }
            }
        }
        if (cls->extended_interfaces.size() > 1) {
            std::unordered_map<std::string, std::string> seen_bases;
            std::unordered_map<std::string, std::string> inherited_type_params;
            for (const auto& ext : cls->extended_interfaces) {
                ClassNode* ec = find_class_node(ext);
                if (ec) {
                    for (const auto& p : ec->parameters) {
                        if (inherited_type_params.count(p.name) && inherited_type_params[p.name] != ec->name) {
                            bool resolved_in_sub = false;
                            for (const auto& sub_p : cls->parameters) {
                                if (sub_p.name == p.name) { resolved_in_sub = true; break; }
                            }
                            if (cls->simple_typedefs.count(p.name)) resolved_in_sub = true;
                            if (!resolved_in_sub) {
                                throw std::runtime_error("Superclass type declaration conflicts must be resolved in subclass: '" + p.name + "' per IEEE 1800-2023 8.26.6.2");
                            }
                        } else {
                            inherited_type_params[p.name] = ec->name;
                        }
                    }
                    for (const auto& b : ec->extended_interfaces) {
                        auto hash_p = b.find('#');
                        std::string base_id = (hash_p != std::string::npos) ? b.substr(0, hash_p) : b;
                        if (seen_bases.count(base_id) && seen_bases[base_id] != b) {
                            throw std::runtime_error("Different specializations of interface class '" + base_id + "' inherited per IEEE 1800-2023 8.26.6.3");
                        }
                        seen_bases[base_id] = b;
                    }
                }
            }
        }
    }

    std::unordered_map<std::string, ModuleNode*> module_defs;
    for (auto& mod : modules) {
        module_defs[mod->name] = mod.get();
    }
    current_module_defs = &module_defs;

    std::string effective_top_name = top_module_name;
    active_config = nullptr;
    active_instance_cell_map.clear();
    active_cell_rebind_map.clear();
    valid_instance_paths.clear();

    if (!top_module_name.empty()) {
        auto cfg_it = Parser::global_configs.find(top_module_name);
        if (cfg_it != Parser::global_configs.end()) {
            active_config = cfg_it->second.get();
            effective_top_name = active_config->design_top_module;
            if (debug_out) {
                *debug_out << "  -> Selected Configuration: '" << active_config->name << "'\n"
                           << "     - Design Top Module: '" << effective_top_name << "'\n";
            }
        }
    }

    std::vector<ModuleNode*> top_modules;
    ModuleNode* top = nullptr;

    if (!effective_top_name.empty()) {
        if (module_defs.find(effective_top_name) != module_defs.end()) {
            top = module_defs.at(effective_top_name);
            top_modules.push_back(top);
            if (debug_out) *debug_out << "  -> Using explicit top module: '" << top->name << "'\n";
        } else {
            throw std::runtime_error("Elaboration error: Top module '" + effective_top_name + "' was not found in parsed sources.");
        }
    } else {
        std::unordered_map<std::string, bool> is_instantiated;
        for (auto& mod : modules) {
            if (mod->is_interface || mod->is_program) continue;
            for (auto& inst : mod->instantiations) {
                is_instantiated[inst->module_type] = true;
            }
        }
        for (auto& mod : modules) {
            if (mod->is_interface || mod->is_program) continue;
            if (!is_instantiated[mod->name]) {
                if (mod->name.rfind("tb_", 0) == 0 || mod->name.find("_tb") != std::string::npos || 
                    mod->name.find("testbench") != std::string::npos || mod->name.find("regression") != std::string::npos) {
                    top = mod.get();
                    top_modules.push_back(top);
                    break;
                }
            }
        }
        if (top_modules.empty()) {
            for (auto& mod : modules) {
                if (mod->is_interface || mod->is_program) continue;
                if (!is_instantiated[mod->name]) {
                    top_modules.push_back(mod.get());
                }
            }
        }
        if (top_modules.empty()) {
            for (auto& mod : modules) {
                if (!mod->is_interface && !mod->is_program) { top_modules.push_back(mod.get()); break; }
            }
        }
        if (top_modules.empty() && !modules.empty()) top_modules.push_back(modules.front().get());
        if (top_modules.empty()) {
            if (debug_out) *debug_out << "  -> No modules found in parsed source.\n";
            return std::move(result);
        }
        top = top_modules.front();
        if (debug_out) *debug_out << "  -> Auto-detected top-level root module: '" << top->name << "'\n";
    }

    // If no explicit configuration was selected, check if a configuration targets this top module
    if (!active_config && top) {
        for (const auto& kv : Parser::global_configs) {
            if (kv.second->design_top_module == top->name) {
                active_config = kv.second.get();
                if (debug_out) {
                    *debug_out << "  -> Auto-applied Configuration: '" << active_config->name 
                               << "' for top module '" << top->name << "'\n";
                }
                break;
            }
        }
    }

    if (active_config) {
        active_instance_cell_map = active_config->instance_cell_map;
        active_cell_rebind_map = active_config->cell_rebind_map;
    }

    defparam_overrides.clear();
    defparam_val_overrides.clear();

    // Map instance hierarchy across the design tree starting at top
    std::unordered_map<std::string, ModuleNode*> instance_to_module;
    std::function<void(ModuleNode*, const std::string&)> map_hierarchy = 
        [&](ModuleNode* cur_mod, const std::string& cur_scope) {
            if (!cur_mod) return;
            instance_to_module[cur_scope] = cur_mod;
            valid_instance_paths.insert(cur_scope);
            for (const auto& inst : cur_mod->instantiations) {
                std::string child_cell = inst->module_type;
                if (active_config) {
                    std::string full_inst_path = cur_scope + "." + inst->instance_name;
                    if (active_instance_cell_map.find(full_inst_path) != active_instance_cell_map.end()) {
                        child_cell = active_instance_cell_map.at(full_inst_path);
                    } else if (active_cell_rebind_map.find(child_cell) != active_cell_rebind_map.end()) {
                        child_cell = active_cell_rebind_map.at(child_cell);
                    }
                }
                std::string child_scope = cur_scope + "." + inst->instance_name;
                auto it = module_defs.find(child_cell);
                if (it != module_defs.end()) {
                    map_hierarchy(it->second, child_scope);
                }
            }
        };
    for (auto* m : top_modules) {
        map_hierarchy(m, m->name);
    }

    // Collect pending defparam statements across all instantiated modules
    struct PendingDefparam {
        std::string declaring_scope;
        ModuleNode* declaring_mod;
        std::string hier_path;
        ExpressionNode* expr;
        std::string file;
        size_t line;
    };
    std::vector<PendingDefparam> pending_defparams;

    for (const auto& kv : instance_to_module) {
        const std::string& inst_scope = kv.first;
        ModuleNode* mod = kv.second;
        for (const auto& dp : mod->defparams) {
            pending_defparams.push_back({inst_scope, mod, dp.hierarchical_path, dp.value_expr.get(), dp.declaring_file, dp.declaring_line});
        }
    }

    struct ResolvedDefparam {
        std::string target_inst_scope;
        std::string target_param;
        std::string declaring_scope;
        ExpressionNode* expr;
        std::string file;
        size_t line;
    };
    std::vector<ResolvedDefparam> resolved_defparams;

    for (const auto& pdef : pending_defparams) {
        size_t last_dot = pdef.hier_path.rfind('.');
        std::string target_param;
        std::string rel_inst_path;
        if (last_dot == std::string::npos) {
            target_param = pdef.hier_path;
            rel_inst_path = "";
        } else {
            rel_inst_path = pdef.hier_path.substr(0, last_dot);
            target_param = pdef.hier_path.substr(last_dot + 1);
        }

        std::string target_inst_scope = "";
        if (rel_inst_path.empty()) {
            target_inst_scope = pdef.declaring_scope;
        } else {
            std::string cand1 = pdef.declaring_scope + "." + rel_inst_path;
            if (instance_to_module.find(cand1) != instance_to_module.end()) {
                target_inst_scope = cand1;
            } else if (instance_to_module.find(rel_inst_path) != instance_to_module.end()) {
                target_inst_scope = rel_inst_path;
            } else {
                std::string cur = pdef.declaring_scope;
                while (!cur.empty()) {
                    std::string cand = cur + "." + rel_inst_path;
                    if (instance_to_module.find(cand) != instance_to_module.end()) {
                        target_inst_scope = cand;
                        break;
                    }
                    auto pdot = cur.rfind('.');
                    if (pdot == std::string::npos) break;
                    cur = cur.substr(0, pdot);
                }
            }
        }

        if (target_inst_scope.empty() || instance_to_module.find(target_inst_scope) == instance_to_module.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam targets non-existent hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 23.10.1");
        }

        ModuleNode* target_mod = instance_to_module.at(target_inst_scope);
        const ParameterDef* target_pdef = nullptr;
        for (const auto& p : target_mod->parameters) {
            if (p.name == target_param) {
                target_pdef = &p;
                break;
            }
        }

        if (!target_pdef) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam targets non-existent parameter '" + target_param + "' on hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 23.10.1");
        }

        if (target_pdef->is_localparam) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam cannot override localparam '" + target_param + "' on hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 6.20.4 & 23.10.1");
        }

        resolved_defparams.push_back({target_inst_scope, target_param, pdef.declaring_scope, pdef.expr, pdef.file, pdef.line});
    }

    bool changed = true;
    for (int pass = 0; pass < 10 && changed; ++pass) {
        changed = false;
        for (const auto& rdp : resolved_defparams) {
            LogicVal lval = eval_const_logic_val(rdp.expr, rdp.declaring_scope);
            uint64_t val = lval.aval;
            auto& inst_map = defparam_overrides[rdp.target_inst_scope];
            auto& inst_val_map = defparam_val_overrides[rdp.target_inst_scope];
            auto it = inst_map.find(rdp.target_param);
            if (it == inst_map.end() || it->second != val || inst_val_map[rdp.target_param] != lval) {
                inst_map[rdp.target_param] = val;
                inst_val_map[rdp.target_param] = lval;
                result.param_map[rdp.target_inst_scope + "." + rdp.target_param] = val;
                result.param_val_map[rdp.target_inst_scope + "." + rdp.target_param] = lval;
                changed = true;
            }
        }
    }

    if (debug_out) {
        for (const auto& kv : defparam_overrides) {
            for (const auto& p : kv.second) {
                if (defparam_val_overrides.count(kv.first) && defparam_val_overrides.at(kv.first).count(p.first) && defparam_val_overrides.at(kv.first).at(p.first).is_string) {
                    *debug_out << "  -> Defparam applied: " << kv.first << "." << p.first << " = \"" << defparam_val_overrides.at(kv.first).at(p.first).str_val << "\"\n";
                } else {
                    *debug_out << "  -> Defparam applied: " << kv.first << "." << p.first << " = " << p.second << "\n";
                }
            }
        }
    }

    for (auto* m : top_modules) {
        elaborate_module(m, m->name, module_defs, nullptr, "", debug_out);
    }
    result.top_scope = top->name;

    min_prec = 0;
    for (const auto& kv : result.timescale_map) {
        if (!kv.second.second.empty()) {
            uint64_t p_fs = Lexer::parse_time_fs(kv.second.second);
            if (p_fs > 0 && (min_prec == 0 || p_fs < min_prec)) {
                min_prec = p_fs;
            }
        }
    }
    if (min_prec > 0) {
        result.global_prec_fs = min_prec;
    }

    // IEEE 1800-2023 §10.6: Net Aliasing & Canonical Net Unification
    struct NetDSU {
        std::vector<size_t> parent;
        void init(size_t n) {
            parent.resize(n);
            for (size_t i = 0; i < n; ++i) parent[i] = i;
        }
        size_t find(size_t i) {
            if (i >= parent.size()) return i;
            if (parent[i] == i) return i;
            return parent[i] = find(parent[i]);
        }
        void unite(size_t i, size_t j) {
            size_t r1 = find(i);
            size_t r2 = find(j);
            if (r1 != r2) {
                if (r1 < r2) parent[r2] = r1;
                else parent[r1] = r2;
            }
        }
    };

    NetDSU dsu;
    dsu.init(result.netlist.size());
    for (const auto& pair : alias_pairs) {
        dsu.unite(pair.net_id1, pair.net_id2);
    }

    result.canonical_net_map.resize(result.netlist.size());
    result.alias_members.resize(result.netlist.size());
    for (size_t i = 0; i < result.netlist.size(); ++i) {
        size_t canon = dsu.find(i);
        result.canonical_net_map[i] = canon;
        result.alias_members[canon].push_back(i);
    }

    // Remap all references in net_map to canonical NetIDs
    for (auto& kv : result.net_map) {
        kv.second = dsu.find(kv.second);
    }

    for (auto& ca : result.continuous_assigns) {
        ca.target.net_id = dsu.find(ca.target.net_id);
    }

    for (auto& g : result.gates) {
        g.out_target.net_id = dsu.find(g.out_target.net_id);
    }

    for (auto& mpd : result.module_path_delays) {
        mpd.src_net_id = dsu.find(mpd.src_net_id);
        mpd.dst_net_id = dsu.find(mpd.dst_net_id);
    }

    for (auto& tc : result.timing_checks) {
        if (tc.ref_net_id != (size_t)-1) tc.ref_net_id = dsu.find(tc.ref_net_id);
        if (tc.data_net_id != (size_t)-1) tc.data_net_id = dsu.find(tc.data_net_id);
        if (tc.notifier_net_id != (size_t)-1) tc.notifier_net_id = dsu.find(tc.notifier_net_id);
    }

    std::vector<SliceBinding> remapped_bindings;
    for (auto& bind : result.slice_bindings) {
        bind.src.net_id = dsu.find(bind.src.net_id);
        bind.dst.net_id = dsu.find(bind.dst.net_id);
        if (bind.src.net_id == bind.dst.net_id && bind.src.offset == bind.dst.offset && bind.src.width == bind.dst.width) {
            continue;
        }
        remapped_bindings.push_back(bind);
    }
    result.slice_bindings = std::move(remapped_bindings);

    for (auto& bp : result.processes) {
        if (bp.wait_target.net_id != (size_t)-1) {
            bp.wait_target.net_id = dsu.find(bp.wait_target.net_id);
        }
    }

    for (auto& cb : result.clocking_blocks) {
        if (cb.clock_net_id != (size_t)-1) {
            cb.clock_net_id = dsu.find(cb.clock_net_id);
        }
        for (auto& sig_kv : cb.signals) {
            if (sig_kv.second.net_id != (size_t)-1) {
                sig_kv.second.net_id = dsu.find(sig_kv.second.net_id);
            }
        }
    }

    // Validate that all instance rules target valid hierarchical paths [CAS-DTINPCIL]
    if (active_config) {
        for (const auto& kv : active_config->instance_cell_map) {
            const std::string& rule_path = kv.first;
            if (valid_instance_paths.find(rule_path) == valid_instance_paths.end()) {
                throw std::runtime_error("error: [CAS-DTINPCIL] Configuration instance rule targets invalid or non-existent hierarchical path '" + rule_path + "'");
            }
        }
    }

    // IEEE Std 1800-2023 §9.2.2.4: Driver Exclusivity & ICPD Check
    struct NetBitDriverInfo {
        std::unordered_set<size_t> writing_procs;
        bool driven_by_strict_proc = false;
        bool targeted_by_pca = false;
        bool has_continuous_assign = false;
        size_t continuous_assign_count = 0;
    };

    std::vector<std::vector<NetBitDriverInfo>> net_bit_drivers(result.netlist.size());
    for (size_t i = 0; i < result.netlist.size(); ++i) {
        uint32_t w = result.netlist[i].width > 0 ? result.netlist[i].width : 1;
        if (w > 1024 && debug_out) {
            *debug_out << "[DRIVER_CHECK] Large net: " << result.netlist[i].name << " width=" << w << "\n";
        }
        if (w > 65536) {
            // Cap driver checking width to avoid allocating gigabytes for unrolled memories / huge vectors
            w = 1;
        }
        net_bit_drivers[i].resize(w);
    }

    struct TargetWriteInfo {
        std::string name;
        int64_t lsb = -1;
        int64_t msb = -1;
        int64_t lsb2 = -1;
        int64_t msb2 = -1;
        bool has_dim2 = false;
    };

    auto get_base_var_name = [](const std::string& name) {
        size_t pos = name.find_first_of(".[");
        if (pos != std::string::npos) return name.substr(0, pos);
        return name;
    };

    std::function<void(StatementNode*, std::unordered_set<std::string>&)> collect_local_vars =
        [&](StatementNode* stmt, std::unordered_set<std::string>& local_vars) {
            if (!stmt) return;
            if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
                for (auto& s : blk->statements) collect_local_vars(s.get(), local_vars);
            } else if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
                for (auto& s : if_s->then_branch) collect_local_vars(s.get(), local_vars);
                for (auto& s : if_s->else_branch) collect_local_vars(s.get(), local_vars);
            } else if (auto for_s = dynamic_cast<ForStatementNode*>(stmt)) {
                collect_local_vars(for_s->init_stmt.get(), local_vars);
                collect_local_vars(for_s->step_stmt.get(), local_vars);
                for (auto& s : for_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(stmt)) {
                for (auto& s : wh_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(stmt)) {
                for (auto& s : rep_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(stmt)) {
                for (auto& s : fo_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto cs_s = dynamic_cast<CaseStatementNode*>(stmt)) {
                for (auto& item : cs_s->items) {
                    for (auto& s : item.statements) collect_local_vars(s.get(), local_vars);
                }
            } else if (auto fe_s = dynamic_cast<ForeachStatementNode*>(stmt)) {
                if (!fe_s->loop_var.empty()) local_vars.insert(fe_s->loop_var);
                for (auto& s : fe_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto vd = dynamic_cast<VarDeclStatementNode*>(stmt)) {
                if (!vd->var_name.empty()) local_vars.insert(vd->var_name);
            }
        };

    std::function<void(StatementNode*, const std::string&, const std::unordered_set<std::string>&, std::vector<TargetWriteInfo>&, std::vector<TargetWriteInfo>&)> collect_writes =
        [&](StatementNode* stmt, const std::string& scope, const std::unordered_set<std::string>& local_vars, std::vector<TargetWriteInfo>& norm_targets, std::vector<TargetWriteInfo>& pca_targets) {
            if (!stmt) return;
            if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
                for (auto& s : blk->statements) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
                for (auto& s : if_s->then_branch) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
                for (auto& s : if_s->else_branch) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto for_s = dynamic_cast<ForStatementNode*>(stmt)) {
                collect_writes(for_s->init_stmt.get(), scope, local_vars, norm_targets, pca_targets);
                collect_writes(for_s->step_stmt.get(), scope, local_vars, norm_targets, pca_targets);
                for (auto& s : for_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(stmt)) {
                for (auto& s : wh_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(stmt)) {
                for (auto& s : rep_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(stmt)) {
                for (auto& s : fo_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto cs_s = dynamic_cast<CaseStatementNode*>(stmt)) {
                for (auto& item : cs_s->items) {
                    for (auto& s : item.statements) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
                }
            } else if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
                for (const auto& t : ba->lhs_targets) {
                    if (local_vars.count(t) || local_vars.count(get_base_var_name(t))) continue;
                    TargetWriteInfo tw{t, -1, -1, -1, -1, false};
                    if (ba->bit_idx) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(ba->bit_idx.get(), scope);
                            if (ba->bit_lsb) {
                                int64_t v2 = (int64_t)eval_const_expr(ba->bit_lsb.get(), scope);
                                tw.msb = std::max(v, v2);
                                tw.lsb = std::min(v, v2);
                            } else {
                                tw.msb = v;
                                tw.lsb = v;
                            }
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    if (ba->bit_idx2) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(ba->bit_idx2.get(), scope);
                            if (ba->bit_lsb2) {
                                int64_t v2 = (int64_t)eval_const_expr(ba->bit_lsb2.get(), scope);
                                tw.msb2 = std::max(v, v2);
                                tw.lsb2 = std::min(v, v2);
                            } else {
                                tw.msb2 = v;
                                tw.lsb2 = v;
                            }
                            tw.has_dim2 = true;
                        } catch (...) {
                            tw.lsb2 = -1;
                            tw.msb2 = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
                if (!local_vars.count(nba->target) && !local_vars.count(get_base_var_name(nba->target))) {
                    TargetWriteInfo tw{nba->target, -1, -1, -1, -1, false};
                    if (nba->bit_idx) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(nba->bit_idx.get(), scope);
                            if (nba->bit_lsb) {
                                int64_t v2 = (int64_t)eval_const_expr(nba->bit_lsb.get(), scope);
                                tw.msb = std::max(v, v2);
                                tw.lsb = std::min(v, v2);
                            } else {
                                tw.msb = v;
                                tw.lsb = v;
                            }
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    if (nba->bit_idx2) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(nba->bit_idx2.get(), scope);
                            if (nba->bit_lsb2) {
                                int64_t v2 = (int64_t)eval_const_expr(nba->bit_lsb2.get(), scope);
                                tw.msb2 = std::max(v, v2);
                                tw.lsb2 = std::min(v, v2);
                            } else {
                                tw.msb2 = v;
                                tw.lsb2 = v;
                            }
                            tw.has_dim2 = true;
                        } catch (...) {
                            tw.lsb2 = -1;
                            tw.msb2 = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto mem = dynamic_cast<MemAssignNode*>(stmt)) {
                if (!local_vars.count(mem->mem_name) && !local_vars.count(get_base_var_name(mem->mem_name))) {
                    TargetWriteInfo tw{mem->mem_name, -1, -1};
                    if (mem->addr_expr) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(mem->addr_expr.get(), scope);
                            tw.lsb = v;
                            tw.msb = v;
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto pa = dynamic_cast<ProceduralAssignNode*>(stmt)) {
                if (!local_vars.count(pa->target) && !local_vars.count(get_base_var_name(pa->target))) {
                    pca_targets.push_back({pa->target, -1, -1});
                }
            } else if (auto pda = dynamic_cast<ProceduralDeassignNode*>(stmt)) {
                if (!local_vars.count(pda->target) && !local_vars.count(get_base_var_name(pda->target))) {
                    pca_targets.push_back({pda->target, -1, -1});
                }
            }
        };

    for (size_t i = 0; i < result.processes.size(); ++i) {
        auto& bp = result.processes[i];
        bool is_strict_proc = bp.proc->is_always_ff || bp.proc->is_always_comb || bp.proc->is_always_latch;

        if (is_strict_proc) {
            std::function<void(const StatementNode*)> check_strict_stmts = [&](const StatementNode* s) {
                if (!s) return;
                if (dynamic_cast<const DelayStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Delay statement (#) is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (dynamic_cast<const EventControlStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Event control (@) is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (dynamic_cast<const WaitConditionStatementNode*>(s) ||
                    dynamic_cast<const WaitForkStatementNode*>(s) ||
                    dynamic_cast<const WaitEventTriggeredStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Wait statement is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (bp.proc->is_always_comb || bp.proc->is_always_latch) {
                    if (dynamic_cast<const ForkStatementNode*>(s)) {
                        throw std::runtime_error("[CAS-STC] Fork-join statement is illegal inside always_comb / always_latch per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
                    if (ba->intra_delay > 0 || ba->has_intra_event) {
                        throw std::runtime_error("[CAS-STC] Intra-assignment timing control is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
                    if (!bp.proc->is_always_ff && (nba->intra_delay > 0 || nba->has_intra_event)) {
                        throw std::runtime_error("[CAS-STC] Intra-assignment timing control is illegal inside always_comb / always_latch per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                    for (const auto& sub : blk->statements) check_strict_stmts(sub.get());
                } else if (auto if_s = dynamic_cast<const IfStatementNode*>(s)) {
                    for (const auto& sub : if_s->then_branch) check_strict_stmts(sub.get());
                    for (const auto& sub : if_s->else_branch) check_strict_stmts(sub.get());
                } else if (auto cs = dynamic_cast<const CaseStatementNode*>(s)) {
                    for (const auto& ci : cs->items) {
                        for (const auto& sub : ci.statements) check_strict_stmts(sub.get());
                    }
                } else if (auto for_s = dynamic_cast<const ForStatementNode*>(s)) {
                    for (const auto& sub : for_s->body) check_strict_stmts(sub.get());
                } else if (auto wh = dynamic_cast<const WhileStatementNode*>(s)) {
                    for (const auto& sub : wh->body) check_strict_stmts(sub.get());
                } else if (auto rep = dynamic_cast<const RepeatStatementNode*>(s)) {
                    for (const auto& sub : rep->body) check_strict_stmts(sub.get());
                } else if (auto fo = dynamic_cast<const ForeverStatementNode*>(s)) {
                    for (const auto& sub : fo->body) check_strict_stmts(sub.get());
                } else if (auto fe = dynamic_cast<const ForeachStatementNode*>(s)) {
                    for (const auto& sub : fe->body) check_strict_stmts(sub.get());
                }
            };
            for (const auto& s : bp.proc->body) {
                check_strict_stmts(s.get());
            }
            if (bp.proc->is_always_latch) {
                bool reads_any = false;
                std::function<void(const ExpressionNode*)> check_expr_reads = [&](const ExpressionNode* e) {
                    if (!e || reads_any) return;
                    if (dynamic_cast<const IdentifierNode*>(e) || dynamic_cast<const IndexSelectNode*>(e) || dynamic_cast<const MemberAccessNode*>(e)) {
                        reads_any = true;
                        return;
                    }
                    if (auto un = dynamic_cast<const UnaryOpNode*>(e)) check_expr_reads(un->operand.get());
                    else if (auto bin = dynamic_cast<const BinaryOpNode*>(e)) { check_expr_reads(bin->lhs.get()); check_expr_reads(bin->rhs.get()); }
                    else if (auto tern = dynamic_cast<const TernaryOpNode*>(e)) { check_expr_reads(tern->condition.get()); check_expr_reads(tern->true_expr.get()); check_expr_reads(tern->false_expr.get()); }
                    else if (auto cat = dynamic_cast<const ConcatNode*>(e)) { for (const auto& el : cat->elements) check_expr_reads(el.get()); }
                    else if (auto fc = dynamic_cast<const FunctionCallNode*>(e)) { for (const auto& a : fc->args) check_expr_reads(a.get()); }
                };
                std::function<void(const StatementNode*)> check_stmt_reads = [&](const StatementNode* s) {
                    if (!s || reads_any) return;
                    if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
                        check_expr_reads(ba->rhs.get());
                        check_expr_reads(ba->bit_idx.get());
                        check_expr_reads(ba->bit_lsb.get());
                    } else if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
                        check_expr_reads(nba->rhs.get());
                        check_expr_reads(nba->bit_idx.get());
                        check_expr_reads(nba->bit_lsb.get());
                    } else if (auto if_s = dynamic_cast<const IfStatementNode*>(s)) {
                        check_expr_reads(if_s->condition.get());
                        for (const auto& sub : if_s->then_branch) check_stmt_reads(sub.get());
                        for (const auto& sub : if_s->else_branch) check_stmt_reads(sub.get());
                    } else if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                        for (const auto& sub : blk->statements) check_stmt_reads(sub.get());
                    } else if (auto cs = dynamic_cast<const CaseStatementNode*>(s)) {
                        check_expr_reads(cs->selector.get());
                        for (const auto& item : cs->items) {
                            if (item.match_expr) check_expr_reads(item.match_expr.get());
                            for (const auto& exp : item.match_exprs) check_expr_reads(exp.get());
                            for (const auto& sub : item.statements) check_stmt_reads(sub.get());
                        }
                    }
                };
                for (const auto& s : bp.proc->body) check_stmt_reads(s.get());
                if (!reads_any) {
                    throw std::runtime_error("[CAS-LATCH] always_latch procedure body shall read at least one variable to determine latch behavior per IEEE 1800-2023 §9.2.2.3");
                }
            }
        }

        std::unordered_set<std::string> local_vars;
        for (auto& s : bp.proc->body) {
            collect_local_vars(s.get(), local_vars);
        }
        std::vector<TargetWriteInfo> norm_targets, pca_targets;
        for (auto& s : bp.proc->body) {
            collect_writes(s.get(), bp.scope, local_vars, norm_targets, pca_targets);
        }

        for (const auto& tw : norm_targets) {
            size_t raw_nid = resolve_target_net_id(tw.name, bp.scope);
            if (raw_nid != (size_t)-1) {
                size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
                if (bp.proc->type == ProcessType::COMBINATIONAL) {
                    result.comb_target_net_ids.insert(nid);
                    result.comb_target_net_ids.insert(raw_nid);
                    if (nid < result.alias_members.size()) {
                        for (size_t a_nid : result.alias_members[nid]) {
                            result.comb_target_net_ids.insert(a_nid);
                        }
                    }
                }
                uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
                uint32_t elem_w = 1;
                int64_t d0_left = 0;
                int64_t d0_right = 0;
                bool has_d0 = false;
                int64_t d1_low = 0;
                auto it_vdm = result.var_dimensions.find(result.netlist[nid].name);
                if (it_vdm == result.var_dimensions.end()) it_vdm = result.var_dimensions.find(tw.name);
                if (it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    has_d0 = true;
                    d0_left = it_vdm->second.dimensions[0].left;
                    d0_right = it_vdm->second.dimensions[0].right;
                    if (it_vdm->second.dimensions.size() > 1) {
                        elem_w = (uint32_t)it_vdm->second.dimensions[1].size();
                        d1_low = it_vdm->second.dimensions[1].low();
                    }
                }
                uint32_t m_off = 0;
                uint32_t m_len = w;
                int64_t m_lsb = 0;
                bool is_member_write = false;
                auto dot_pos = tw.name.rfind('.');
                if (dot_pos != std::string::npos) {
                    std::string memb = tw.name.substr(dot_pos + 1);
                    if (resolve_struct_member_slice(nid, memb, bp.scope, m_off, m_len, m_lsb)) {
                        is_member_write = true;
                    }
                }
                if (is_member_write) {
                    if (tw.lsb >= 0 && tw.msb >= 0) {
                        int64_t eff_lsb = tw.lsb >= m_lsb ? (tw.lsb - m_lsb) : tw.lsb;
                        int64_t eff_msb = tw.msb >= m_lsb ? (tw.msb - m_lsb) : tw.msb;
                        int64_t start_b = (int64_t)m_off + eff_lsb;
                        int64_t end_b = (int64_t)m_off + eff_msb;
                        int64_t low = std::max((int64_t)0, std::min(start_b, end_b));
                        int64_t high = std::min((int64_t)w - 1, std::max(start_b, end_b));
                        for (int64_t b = low; b <= high; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    } else {
                        for (uint32_t b = m_off; b < m_off + m_len && b < w; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    }
                } else if (tw.lsb >= 0 && tw.msb >= 0) {
                    int64_t eff_lsb = tw.lsb;
                    int64_t eff_msb = tw.msb;
                    if (has_d0) {
                        if (d0_left >= d0_right) {
                            eff_lsb = tw.lsb - d0_right;
                            eff_msb = tw.msb - d0_right;
                        } else {
                            eff_lsb = d0_right - tw.msb;
                            eff_msb = d0_right - tw.lsb;
                        }
                    }
                    int64_t act_lsb = eff_lsb * (int64_t)elem_w;
                    int64_t act_msb = eff_msb * (int64_t)elem_w + (int64_t)elem_w - 1;
                    if (tw.has_dim2 && tw.lsb2 >= 0 && tw.msb2 >= 0) {
                        int64_t eff_lsb2 = tw.lsb2 >= d1_low ? (tw.lsb2 - d1_low) : tw.lsb2;
                        int64_t eff_msb2 = tw.msb2 >= d1_low ? (tw.msb2 - d1_low) : tw.msb2;
                        act_lsb = eff_lsb * (int64_t)elem_w + eff_lsb2;
                        act_msb = eff_msb * (int64_t)elem_w + eff_msb2;
                    }
                    if (act_lsb < (int64_t)net_bit_drivers[nid].size() && act_msb >= 0) {
                        int64_t low = std::max<int64_t>(0, act_lsb);
                        int64_t high = std::min(act_msb, (int64_t)net_bit_drivers[nid].size() - 1);
                        for (int64_t b = low; b <= high; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    }
                } else {
                    for (uint32_t b = 0; b < w; ++b) {
                        if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                        if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                    }
                }
            }
        }

        for (const auto& tw : pca_targets) {
            size_t raw_nid = resolve_target_net_id(tw.name, bp.scope);
            if (raw_nid != (size_t)-1) {
                size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
                if (bp.proc->type == ProcessType::COMBINATIONAL) {
                    result.comb_target_net_ids.insert(nid);
                    result.comb_target_net_ids.insert(raw_nid);
                    if (nid < result.alias_members.size()) {
                        for (size_t a_nid : result.alias_members[nid]) {
                            result.comb_target_net_ids.insert(a_nid);
                        }
                    }
                }
                uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
                for (uint32_t b = 0; b < w; ++b) {
                    net_bit_drivers[nid][b].targeted_by_pca = true;
                }
            }
        }
    }

    for (const auto& ca : result.continuous_assigns) {
        size_t raw_nid = ca.target.net_id;
        size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
        uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
        uint32_t off = ca.target.offset;
        uint32_t len = ca.target.width > 0 ? ca.target.width : 1;
        for (uint32_t b = off; b < off + len && b < w; ++b) {
            net_bit_drivers[nid][b].continuous_assign_count++;
            net_bit_drivers[nid][b].has_continuous_assign = true;
        }
    }

    for (const auto& bind : result.slice_bindings) {
        size_t raw_nid = bind.dst.net_id;
        size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
        uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
        uint32_t off = bind.dst.offset;
        uint32_t len = bind.dst.width > 0 ? bind.dst.width : 1;
        for (uint32_t b = off; b < off + len && b < w; ++b) {
            net_bit_drivers[nid][b].has_continuous_assign = true;
        }
    }

    for (size_t nid = 0; nid < result.netlist.size(); ++nid) {
        const auto& net = result.netlist[nid];
        uint32_t w = net.width > 0 ? net.width : 1;
        for (uint32_t b = 0; b < w; ++b) {
            const auto& bd = net_bit_drivers[nid][b];
            // Check procedural write to net (wire)
            if (net.kind == NetKind::WIRE && !bd.writing_procs.empty()) {
                if (!net.type_name.empty()) {
                    const_cast<Net&>(net).kind = NetKind::VAR;
                } else {
                    throw std::runtime_error("Procedural assignment to net '" + net.name + "' is illegal per IEEE 1800-2023 10.3");
                }
            }

            // Check variable driven by both continuous assign and procedural block
            if (net.kind == NetKind::VAR && bd.has_continuous_assign && !bd.writing_procs.empty()) {
                std::cerr << "[CAS-MVPD-DEBUG] Net: " << net.name << " bit: " << b << "\n";
                std::cerr << "  writing_procs size=" << bd.writing_procs.size() << "\n";
                for (auto proc_idx : bd.writing_procs) {
                    if (proc_idx < result.processes.size()) {
                        std::cerr << "    proc=" << result.processes[proc_idx].scope << "\n";
                    }
                }
                for (const auto& ca : result.continuous_assigns) {
                    size_t raw_n = ca.target.net_id;
                    size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                    if (cn == nid) {
                        std::cerr << "    CA: scope=" << ca.scope << " off=" << ca.target.offset 
                                  << " w=" << ca.target.width << "\n";
                    }
                }
                for (const auto& bind : result.slice_bindings) {
                    size_t raw_n = bind.dst.net_id;
                    size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                    if (cn == nid) {
                        std::cerr << "    BIND dst: net=" << result.netlist[bind.dst.net_id].name << " off=" << bind.dst.offset << "\n";
                        std::cerr << "         src: net=" << result.netlist[bind.src.net_id].name << " off=" << bind.src.offset << "\n";
                    }
                }
                throw std::runtime_error("[CAS-MVPD] Variable '" + net.name + "' driven by continuous assignment and procedural statement per IEEE 1800-2023 6.5");
            }

            if (bd.driven_by_strict_proc) {
                if (bd.writing_procs.size() > 1 || bd.has_continuous_assign) {
                    std::string var_name = net.name;
                    auto dot_pos = var_name.rfind('.');
                    if (dot_pos != std::string::npos) var_name = var_name.substr(dot_pos + 1);
                    throw std::runtime_error("[CAS-ICPD] Illegal combination of procedural drivers: variable '" + 
                                             var_name + "' driven in 'always_ff'/'always_comb' cannot be driven by multiple processes");
                }
            }

            // IEEE 1800-2023 §6.5 & §10.3.2: Variables cannot have multiple continuous drivers
            if (net.kind == NetKind::VAR) {
                if (bd.continuous_assign_count > 1) {
                    std::string var_name = net.name;
                    std::cerr << "[CAS-MCD-DEBUG] Variable: " << var_name << " bit: " << b 
                              << " driver count: " << bd.continuous_assign_count << "\n";
                    for (const auto& ca : result.continuous_assigns) {
                        size_t raw_n = ca.target.net_id;
                        size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                        if (cn == nid) {
                            std::cerr << "   CA: scope=" << ca.scope << " off=" << ca.target.offset 
                                      << " w=" << ca.target.width << "\n";
                        }
                    }
                    auto dot_pos = var_name.rfind('.');
                    if (dot_pos != std::string::npos) var_name = var_name.substr(dot_pos + 1);
                    throw std::runtime_error("[CAS-MCD] Illegal combination of continuous drivers: variable '" + 
                                             var_name + "' cannot be driven by multiple continuous assignments.");
                }
            }
        }
    }

    return std::move(result);
}
