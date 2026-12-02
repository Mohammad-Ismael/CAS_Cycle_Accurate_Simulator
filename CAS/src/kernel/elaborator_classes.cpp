#include "elaborator_internal.hpp"

void Elaborator::elaborate_packages_and_classes(std::vector<std::unique_ptr<ModuleNode>>& modules, std::ostream* debug_out) {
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
}
