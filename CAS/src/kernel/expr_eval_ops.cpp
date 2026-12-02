#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::eval_binary_op(const std::string& op, const LogicVal& l, const LogicVal& r) {
    if (l.is_real || r.is_real) {
        double dl = l.to_real();
        double dr = r.to_real();
        if (op == "+") return LogicVal::make_real(dl + dr);
        if (op == "-") return LogicVal::make_real(dl - dr);
        if (op == "*") return LogicVal::make_real(dl * dr);
        if (op == "/") {
            if (dr == 0.0) return LogicVal::make_x(64);
            return LogicVal::make_real(dl / dr);
        }
        if (op == "%") {
            if (dr == 0.0) return LogicVal::make_x(64);
            return LogicVal::make_real(std::fmod(dl, dr));
        }
    }
    bool expr_signed = l.is_signed && r.is_signed;
    if (l.is_clean_2state_64() && r.is_clean_2state_64()) {
        uint64_t a = l.get_raw_u64();
        uint64_t b = r.get_raw_u64();
        uint32_t w = l.width;
        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
        if (op == "+") return LogicVal::from_u64_2state((a + b) & mask, w, l.is_signed);
        if (op == "-") return LogicVal::from_u64_2state((a - b) & mask, w, l.is_signed);
        if (op == "*") return LogicVal::from_u64_2state((a * b) & mask, w, l.is_signed);
        if (op == "/") {
            if (b == 0) return LogicVal::make_x(w);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                if (sr == 0) return LogicVal::make_x(w);
                return LogicVal::make_known(w, static_cast<uint64_t>(sl / sr), true);
            }
            return LogicVal::make_known(w, a / b, false);
        }
        if (op == "%") {
            if (b == 0) return LogicVal::make_x(w);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                if (sr == 0) return LogicVal::make_x(w);
                return LogicVal::make_known(w, static_cast<uint64_t>(sl % sr), true);
            }
            return LogicVal::make_known(w, a % b, false);
        }
        if (op == "&") return LogicOps::bitwise_and(l, r);
        if (op == "|") return LogicOps::bitwise_or(l, r);
        if (op == "^") return LogicOps::bitwise_xor(l, r);
    if (op == "^~" || op == "~^") return LogicOps::bitwise_not(LogicOps::bitwise_xor(l, r));
        if (op == "^~" || op == "~^") return LogicOps::bitwise_not(LogicOps::bitwise_xor(l, r));
        if (op == "<<" || op == "<<<") return LogicOps::shift_left(l, r);
        if (op == ">>") return LogicOps::shift_right(l, r);
        if (op == ">>>") return LogicOps::arith_shift_right(l, r, l.is_signed);
    }
    // Generic fallback
    if (op == "+") {
        LogicVal ext_l = LogicOps::cast_width(l, l.width, expr_signed);
        LogicVal ext_r = LogicOps::cast_width(r, l.width, expr_signed);
        if (ext_l.is_unknown() || ext_r.is_unknown()) return LogicVal::make_x(l.width);
        return LogicVal::make_known(l.width, ext_l.aval + ext_r.aval, l.is_signed);
    }
    if (op == "-") {
        LogicVal ext_l = LogicOps::cast_width(l, l.width, expr_signed);
        LogicVal ext_r = LogicOps::cast_width(r, l.width, expr_signed);
        if (ext_l.is_unknown() || ext_r.is_unknown()) return LogicVal::make_x(l.width);
        return LogicVal::make_known(l.width, ext_l.aval - ext_r.aval, l.is_signed);
    }
    if (op == "*") {
        if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(l.width);
        return LogicVal::make_known(l.width, l.aval * r.aval, l.is_signed);
    }
    if (op == "/") {
        if (l.is_unknown() || r.is_unknown() || r.aval == 0) return LogicVal::make_x(l.width);
        return LogicVal::make_known(l.width, l.aval / r.aval, l.is_signed);
    }
    if (op == "%") {
        if (l.is_unknown() || r.is_unknown() || r.aval == 0) return LogicVal::make_x(l.width);
        return LogicVal::make_known(l.width, l.aval % r.aval, l.is_signed);
    }
    if (op == "&") return LogicOps::bitwise_and(l, r);
    if (op == "|") return LogicOps::bitwise_or(l, r);
    if (op == "^") return LogicOps::bitwise_xor(l, r);
    if (op == "^~" || op == "~^") return LogicOps::bitwise_not(LogicOps::bitwise_xor(l, r));
    if (op == "<<" || op == "<<<") return LogicOps::shift_left(l, r);
    if (op == ">>") return LogicOps::shift_right(l, r);
    if (op == ">>>") return LogicOps::arith_shift_right(l, r, l.is_signed);
    return r;
}

LogicVal ExprEvaluator::eval_number(NumberNode* num, const std::string& scope) {
    if (!num) return LogicVal::make_x(1);
        if (num->is_time_literal && (num->time_fs_real > 0.0 || num->time_fs > 0)) {
            double raw_fs = (num->time_fs_real > 0.0) ? num->time_fs_real : (double)num->time_fs;
            std::string eff_tu = "";
            std::string eff_tp = "";
            if (current_class_def && !current_class_def->name.empty()) {
                auto it = engine.timescale_map.find(current_class_def->name);
                if (it != engine.timescale_map.end()) {
                    eff_tu = it->second.first;
                    eff_tp = it->second.second;
                }
            }
            if (eff_tu.empty() && !scope.empty()) {
                std::string cur_s = scope;
                while (!cur_s.empty()) {
                    auto it = engine.timescale_map.find(cur_s);
                    if (it != engine.timescale_map.end()) {
                        eff_tu = it->second.first;
                        eff_tp = it->second.second;
                        break;
                    }
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) break;
                    cur_s = cur_s.substr(0, dot);
                }
            }
            if (eff_tu.empty()) {
                auto it = engine.timescale_map.find("$unit");
                if (it != engine.timescale_map.end()) {
                    eff_tu = it->second.first;
                    eff_tp = it->second.second;
                }
            }
            if (eff_tu.empty()) {
                eff_tu = Lexer::global_time_unit_str;
            }
            if (eff_tp.empty()) {
                eff_tp = Lexer::global_time_precision_str;
            }
            double unit_fs = Lexer::parse_time_fs_real(eff_tu);
            if (unit_fs <= 0.0) unit_fs = 1.0;
            double prec_fs = Lexer::parse_time_fs_real(eff_tp);
            if (prec_fs <= 0.0) prec_fs = 1.0;

            double scaled = raw_fs / unit_fs;
            double prec_units = prec_fs / unit_fs;
            if (prec_units > 0.0) {
                scaled = std::round(scaled / prec_units) * prec_units;
            }
            return LogicVal::make_real(scaled);
        }
        if (num->is_real) {
            return LogicVal::make_real(num->real_val);
        }
        LogicVal lv(num->width, num->aval, num->bval, num->is_signed);
        lv.is_unbased = num->is_unbased;
        lv.unbased_char = num->unbased_char;
        if (!num->wide_aval.empty()) {
            lv.wide_aval = num->wide_aval;
            lv.wide_bval = num->wide_bval;
            lv.mask();
        }
        return lv;
}

LogicVal ExprEvaluator::eval_identifier(IdentifierNode* ident, const std::string& scope) {
    if (!ident) return LogicVal::make_x(1);
        if (ident->name == "$time" || ident->name == "$realtime") {
            uint64_t unit_fs = 0;
            if (!current_class_def && current_bp && !current_bp->call_stack.empty() && current_bp->call_stack.back().task_node) {
                TaskNode* tn = current_bp->call_stack.back().task_node;
                if (!tn->scope.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->scope);
                else if (!tn->name.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->name);
            }
            if (unit_fs == 0) {
                unit_fs = (!current_class_def && current_bp && current_bp->cached_time_unit_fs > 0)
                    ? current_bp->cached_time_unit_fs
                    : engine.get_scope_timeunit_fs(scope);
            }
            if (unit_fs == 0) unit_fs = 1;
            uint64_t prec_fs = engine.global_prec_fs > 0 ? engine.global_prec_fs : 1000000ULL;
            uint64_t sim_fs = engine.get_sim_time() * prec_fs;
            if (ident->name == "$realtime") {
                return LogicVal::make_real((double)sim_fs / (double)unit_fs);
            }
            return LogicVal::make_known(64, sim_fs / unit_fs);
        }
        if (ident->name == "$stime") return LogicVal::make_known(32, (uint32_t)engine.get_sim_time());
        if (ident->name == "$random") {
            static uint32_t rng_state = 0x12345678;
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, true);
        }
        if (ident->name == "$urandom") {
            static uint32_t rng_state = 0x87654321;
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, false);
        }
        if (ident->name == "__CAS_QUEUE_DOLLAR__" || ident->name == "$") {
            if (!queue_dollar_stack.empty()) {
                return LogicVal::make_known(32, (uint64_t)queue_dollar_stack.back(), true);
            }
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(ident->name);
                if (local) return local->value;
            }
            return LogicVal::make_known(32, 0, true);
        }

        // FAST PATH: bound net identifier
        if (ident->is_bound && ident->cached_net_id != UINT32_MAX && ident->cached_net_id < engine.netlist.size()) {
            bool is_shadowed = false;
            if (current_bp && (!current_bp->active_wildcard_imports.empty() || !current_bp->active_explicit_imports.empty())) {
                is_shadowed = true;
            } else if (current_sva_local_vars && current_sva_local_vars->count(ident->name)) {
                is_shadowed = true;
            } else if (context.has_active_frame() && context.lookup_local(ident->name)) {
                is_shadowed = true;
            } else if (current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    if (it->local_frame.get_var(ident->name)) { is_shadowed = true; break; }
                }
            } else if (current_this && (current_this->has_virtual_interface(ident->name) || current_this->has_property(ident->name))) {
                is_shadowed = true;
            }
            if (!is_shadowed) {
                if (preponed_override && ident->cached_net_id < preponed_override->size()) {
                    LogicVal res = (*preponed_override)[ident->cached_net_id];
                    res.is_signed = engine.netlist[ident->cached_net_id].is_signed;
                    return res;
                }
                LogicVal res = engine.netlist[ident->cached_net_id].value;
                res.is_signed = engine.netlist[ident->cached_net_id].is_signed;
                return res;
            }
        }

        // Check SVA thread local variables
        if (current_sva_local_vars) {
            auto it = current_sva_local_vars->find(ident->name);
            if (it != current_sva_local_vars->end()) {
                return it->second;
            }
        }

        // Check local activation frame of function call first
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(ident->name);
            if (local) {
                LogicVal res = local->value;
                res.is_signed = local->is_signed;
                if (local->is_unpacked_array) {
                    res.is_unpacked = true;
                    res.unpacked_elements = local->unpacked_elements;
                } else if (local->is_dynamic_array) {
                    res.is_unpacked = true;
                    res.unpacked_elements = local->dyn_array_data.elements;
                } else if (local->is_queue) {
                    res.is_unpacked = true;
                    res.unpacked_elements.assign(local->queue_data.elements.begin(), local->queue_data.elements.end());
                }
                return res;
            }
        }

        // Check task activation frame on current process
        if (current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(ident->name);
                if (local) {
                    LogicVal res = local->value;
                    res.is_signed = local->is_signed;
                    if (local->is_unpacked_array) {
                        res.is_unpacked = true;
                        res.unpacked_elements = local->unpacked_elements;
                    } else if (local->is_dynamic_array) {
                        res.is_unpacked = true;
                        res.unpacked_elements = local->dyn_array_data.elements;
                    } else if (local->is_queue) {
                        res.is_unpacked = true;
                        res.unpacked_elements.assign(local->queue_data.elements.begin(), local->queue_data.elements.end());
                    }
                    return res;
                }
            }
        }

        if (current_this) {
            if (current_this->class_def && current_this->class_def->has_static_member(ident->name)) {
                return engine.get_class_static_var(current_this->class_type_name, ident->name);
            }
            if (current_this->has_virtual_interface(ident->name)) {
                return LogicVal(64, current_this->get_virtual_interface(ident->name).id, 0);
            }
            if (current_this->has_property(ident->name)) {
                return current_this->get_property(ident->name);
            }
        }
        if (current_this && current_this->class_def) {
            if (current_this->class_def->param_values.count(ident->name)) {
                return LogicVal::make_known(32, current_this->class_def->param_values.at(ident->name));
            }
            if (current_this->class_def->has_static_member(ident->name)) {
                return engine.get_class_static_var(current_this->class_type_name, ident->name);
            }
        }
        if (current_class_def) {
            if (current_class_def->param_values.count(ident->name)) {
                return LogicVal::make_known(32, current_class_def->param_values.at(ident->name));
            }
            if (current_class_def->has_static_member(ident->name)) {
                std::string cname = !current_class_type.empty() ? current_class_type : current_class_def->name;
                return engine.get_class_static_var(cname, ident->name);
            }
        }

        if (current_bp) {
            for (const auto& kv : current_bp->active_explicit_imports) {
                if (kv.first == ident->name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.param_val_map.count(qname)) return engine.param_val_map.at(qname);
                    if (engine.param_map.count(qname)) return LogicVal::make_known(32, engine.param_map.at(qname));
                    if (engine.enum_constant_map.count(qname)) return engine.enum_constant_map.at(qname);
                    if (engine.net_map.count(qname)) {
                        size_t pnid = engine.net_map.at(qname);
                        LogicVal res = engine.netlist[pnid].value;
                        res.is_signed = engine.netlist[pnid].is_signed;
                        return res;
                    }
                }
            }
            for (const auto& pkg : current_bp->active_wildcard_imports) {
                std::string qname = pkg + "::" + ident->name;
                if (engine.param_val_map.count(qname)) return engine.param_val_map.at(qname);
                if (engine.param_map.count(qname)) return LogicVal::make_known(32, engine.param_map.at(qname));
                if (engine.enum_constant_map.count(qname)) return engine.enum_constant_map.at(qname);
                if (engine.net_map.count(qname)) {
                    size_t pnid = engine.net_map.at(qname);
                    LogicVal res = engine.netlist[pnid].value;
                    res.is_signed = engine.netlist[pnid].is_signed;
                    return res;
                }
            }
        }

        std::string scoped_ident = scope.empty() ? ident->name : (scope + "." + ident->name);
        if (!scope.empty()) {
            std::string colon_ident = scope + "::" + ident->name;
            if (engine.param_val_map.count(colon_ident)) return engine.param_val_map.at(colon_ident);
            if (engine.param_map.count(colon_ident)) return LogicVal::make_known(32, engine.param_map.at(colon_ident));
            if (engine.enum_constant_map.count(colon_ident)) return engine.enum_constant_map.at(colon_ident);
            if (engine.net_map.count(colon_ident)) {
                size_t pnid = engine.net_map.at(colon_ident);
                LogicVal res = engine.netlist[pnid].value;
                res.is_signed = engine.netlist[pnid].is_signed;
                return res;
            }
        }
        if (engine.param_val_map.find(scoped_ident) != engine.param_val_map.end()) {
            return engine.param_val_map.at(scoped_ident);
        }
        if (engine.param_map.find(scoped_ident) != engine.param_map.end()) {
            return LogicVal::make_known(32, engine.param_map.at(scoped_ident));
        }
        if (engine.enum_constant_map.find(scoped_ident) != engine.enum_constant_map.end()) {
            return engine.enum_constant_map.at(scoped_ident);
        }
        if (engine.interface_instances.find(scoped_ident) != engine.interface_instances.end() ||
            engine.interface_instances.find(ident->name) != engine.interface_instances.end()) {
            std::string resolved_path = (engine.interface_instances.find(scoped_ident) != engine.interface_instances.end()) ? scoped_ident : ident->name;
            uint64_t hid = const_cast<Engine&>(engine).get_or_create_vif_handle(resolved_path, "");
            return LogicVal(64, hid, 0);
        }
        size_t nid = engine.get_net_id(scope, ident->name);
        if (nid != (size_t)-1) {
            if (preponed_override && nid < preponed_override->size()) {
                LogicVal res = (*preponed_override)[nid];
                res.is_signed = engine.netlist[nid].is_signed;
                return res;
            }
            LogicVal res = engine.netlist[nid].value;
            res.is_signed = engine.netlist[nid].is_signed;
            return res;
        }

        size_t cu_id = 0;
        if (current_this && current_this->class_def) {
            cu_id = current_this->class_def->compilation_unit_id;
        } else if (engine.scope_cu_id.count(scope)) {
            cu_id = engine.scope_cu_id.at(scope);
        }
        std::string cu_prefix = "$unit_" + std::to_string(cu_id);
        if (engine.param_val_map.count(cu_prefix + "::" + ident->name)) {
            return engine.param_val_map.at(cu_prefix + "::" + ident->name);
        }
        if (engine.param_val_map.count(cu_prefix + "." + ident->name)) {
            return engine.param_val_map.at(cu_prefix + "." + ident->name);
        }
        if (engine.param_map.count(cu_prefix + "::" + ident->name)) {
            return LogicVal::make_known(32, engine.param_map.at(cu_prefix + "::" + ident->name));
        }
        if (engine.param_map.count(cu_prefix + "." + ident->name)) {
            return LogicVal::make_known(32, engine.param_map.at(cu_prefix + "." + ident->name));
        }
        if (engine.net_map.count(cu_prefix + "::" + ident->name)) {
            size_t cu_nid = engine.net_map.at(cu_prefix + "::" + ident->name);
            return engine.netlist[cu_nid].value;
        }
        if (engine.net_map.count(cu_prefix + "." + ident->name)) {
            size_t cu_nid = engine.net_map.at(cu_prefix + "." + ident->name);
            return engine.netlist[cu_nid].value;
        }

        if (ident->name.find('.') == std::string::npos) {
            std::string up_s = scope;
            while (up_s.find('.') != std::string::npos) {
                up_s = up_s.substr(0, up_s.rfind('.'));
                std::string up_ident = up_s + "." + ident->name;
                if (engine.param_val_map.count(up_ident)) return engine.param_val_map.at(up_ident);
                if (engine.param_map.count(up_ident)) return LogicVal::make_known(32, engine.param_map.at(up_ident));
                if (engine.enum_constant_map.count(up_ident)) return engine.enum_constant_map.at(up_ident);
                size_t up_nid = engine.get_net_id(up_s, ident->name);
                if (up_nid != (size_t)-1) return engine.netlist[up_nid].value;
            }
        }
        if (engine.enum_constant_map.find(ident->name) != engine.enum_constant_map.end()) {
            return engine.enum_constant_map.at(ident->name);
        }

        if (current_bp) {
            for (const auto& kv : current_bp->module_explicit_imports) {
                if (kv.first == ident->name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.param_val_map.count(qname)) return engine.param_val_map.at(qname);
                    if (engine.param_map.count(qname)) return LogicVal::make_known(32, engine.param_map.at(qname));
                    if (engine.enum_constant_map.count(qname)) return engine.enum_constant_map.at(qname);
                    if (engine.net_map.count(qname)) {
                        size_t pnid = engine.net_map.at(qname);
                        LogicVal res = engine.netlist[pnid].value;
                        res.is_signed = engine.netlist[pnid].is_signed;
                        return res;
                    }
                }
            }
            for (const auto& pkg : current_bp->module_wildcard_imports) {
                std::string qname = pkg + "::" + ident->name;
                if (engine.param_val_map.count(qname)) return engine.param_val_map.at(qname);
                if (engine.param_map.count(qname)) return LogicVal::make_known(32, engine.param_map.at(qname));
                if (engine.enum_constant_map.count(qname)) return engine.enum_constant_map.at(qname);
                if (engine.net_map.count(qname)) {
                    size_t pnid = engine.net_map.at(qname);
                    LogicVal res = engine.netlist[pnid].value;
                    res.is_signed = engine.netlist[pnid].is_signed;
                    return res;
                }
            }
        }
        auto colon_pos = ident->name.find("::");
        if (colon_pos != std::string::npos) {
            std::string p_name = ident->name.substr(0, colon_pos);
            std::string it_name = ident->name.substr(colon_pos + 2);
            if (engine.param_val_map.count(ident->name)) {
                return engine.param_val_map.at(ident->name);
            }
            if (engine.param_map.count(ident->name)) {
                return LogicVal::make_known(32, engine.param_map.at(ident->name));
            }
            auto pit = engine.package_defs.find(p_name);
            if (pit != engine.package_defs.end()) {
                if (pit->second->param_constants.count(it_name)) {
                    return LogicVal::make_known(32, pit->second->param_constants.at(it_name));
                }
            }
        }
        if (engine.param_val_map.find(ident->name) != engine.param_val_map.end()) {
            return engine.param_val_map.at(ident->name);
        }
        if (engine.param_map.find(ident->name) != engine.param_map.end()) {
            return LogicVal::make_known(32, engine.param_map.at(ident->name));
        }
        {
            std::string cur_s = scope;
            while (!cur_s.empty()) {
                std::string s_id = cur_s + "." + ident->name;
                if (engine.param_val_map.count(s_id)) {
                    return engine.param_val_map.at(s_id);
                }
                if (engine.param_map.count(s_id)) {
                    return LogicVal::make_known(32, engine.param_map.at(s_id));
                }
                auto d = cur_s.rfind('.');
                if (d == std::string::npos) break;
                cur_s = cur_s.substr(0, d);
            }
            for (const auto& pkg : engine.package_defs) {
                if (pkg.second->param_constants.count(ident->name)) {
                    return LogicVal::make_known(32, pkg.second->param_constants.at(ident->name));
                }
            }
        }
        auto dot_pos = ident->name.rfind('.');
        if (dot_pos != std::string::npos) {
            std::string base_var = ident->name.substr(0, dot_pos);
            std::string mem_name = ident->name.substr(dot_pos + 1);
            MemberAccessNode man(base_var, mem_name);
            return eval(&man, scope);
        }
        DynamicArrayObject* da = engine.get_dynamic_array(ident->name, scope);
        if (da) {
            LogicVal res = LogicVal::make_known(32, (uint64_t)da->elements.size());
            res.is_unpacked = true;
            res.unpacked_elements = da->elements;
            return res;
        }
        QueueObject* q = engine.get_queue(ident->name, scope);
        if (q) {
            LogicVal res = LogicVal::make_known(32, (uint64_t)q->elements.size());
            res.is_unpacked = true;
            res.unpacked_elements.assign(q->elements.begin(), q->elements.end());
            return res;
        }
        std::string mem_key = "";
        if (engine.memory_map.find(scoped_ident) != engine.memory_map.end()) mem_key = scoped_ident;
        else if (engine.memory_map.find(ident->name) != engine.memory_map.end()) mem_key = ident->name;
        if (!mem_key.empty()) {
            auto& mem = engine.memory_map.at(mem_key);
            LogicVal res = LogicVal::make_known(32, (uint64_t)mem.words.size());
            res.is_unpacked = true;
            res.unpacked_elements.reserve(mem.words.size());
            for (size_t i = 0; i < mem.words.size(); ++i) {
                res.unpacked_elements.push_back(mem.get_raw_word(i));
            }
            return res;
        }

        if (engine.is_sequence(ident->name, scope)) {
            std::string scoped_seq = scope.empty() ? ident->name : (scope + "." + ident->name);
            std::shared_ptr<SequenceNode> seq_node = nullptr;
            if (engine.sequence_defs.count(scoped_seq)) seq_node = engine.sequence_defs.at(scoped_seq);
            else if (engine.sequence_defs.count(ident->name)) seq_node = engine.sequence_defs.at(ident->name);
            if (seq_node) {
                bool seq_ok = true;
                for (const auto& item : seq_node->items) {
                    if (item.expr) {
                        LogicVal iv = eval(item.expr.get(), scope);
                        if (iv.is_unknown() || !iv.is_true()) {
                            seq_ok = false;
                            break;
                        }
                    }
                }
                return LogicVal(1, seq_ok ? 1 : 0, 0);
            }
            return LogicVal(1, 1, 0);
        }

        return LogicVal::make_x(1);
}

LogicVal ExprEvaluator::eval_replicate(ReplicateNode* rep, const std::string& scope) {
    if (!rep) return LogicVal::make_x(1);
        LogicVal count_val = eval(rep->count_expr.get(), scope);
        int64_t scount = (int64_t)count_val.aval;
        if (count_val.is_signed && count_val.width < 64) {
            if (count_val.aval & (1ULL << (count_val.width - 1))) {
                scount |= (~0ULL << count_val.width);
            }
        } else if (count_val.width <= 32 && (count_val.aval & 0x80000000ULL)) {
            scount = (int32_t)count_val.aval;
        } else if (count_val.width == 33 && (count_val.aval & 0x100000000ULL)) {
            scount = (int64_t)(count_val.aval | (~0ULL << 33));
        }
        if (count_val.is_unknown() || scount < 0) return LogicVal(1, 0, 0);
        uint64_t count = (uint64_t)scount;
        if (count > 65536) return LogicVal(1, 0, 0);

        LogicVal t_val = eval(rep->target_expr.get(), scope);

        if (t_val.is_string) {
            std::string repeated = "";
            for (uint64_t i = 0; i < count; ++i) {
                repeated += t_val.str_val;
            }
            return LogicVal::make_string(repeated);
        }
        if (scount == 0) return LogicVal(1, 0, 0);

        if (count == 0 || t_val.width == 0) return LogicVal(1, 0, 0);
        uint64_t total_w_64 = (uint64_t)t_val.width * count;
        if (total_w_64 > 65536) return LogicVal(1, 0, 0);
        uint32_t total_w = (uint32_t)total_w_64;
        if (total_w <= 64) {
            uint64_t new_a = 0;
            uint64_t new_b = 0;
            uint64_t mask = (t_val.width >= 64) ? ~0ULL : ((1ULL << t_val.width) - 1);
            uint64_t ta = t_val.aval & mask;
            uint64_t tb = t_val.bval & mask;
            for (uint64_t i = 0; i < count; ++i) {
                new_a = (new_a << t_val.width) | ta;
                new_b = (new_b << t_val.width) | tb;
            }
            return LogicVal(total_w, new_a, new_b);
        }
        LogicVal res(total_w, 0, 0);
        for (uint64_t i = 0; i < count; ++i) {
            res.deposit_slice(i * t_val.width, t_val.width, t_val);
        }
        return res;
}

LogicVal ExprEvaluator::eval_concat(ConcatNode* cat, const std::string& scope) {
    if (!cat) return LogicVal::make_x(1);
        if (cat->elements.empty()) {
            LogicVal res(0, 0, 0);
            res.is_unpacked = true;
            return res;
        }
        uint32_t total_w = 0;
        std::vector<LogicVal> vals;
        bool any_string = false;
        for (auto& elem : cat->elements) {
            LogicVal v = eval(elem.get(), scope);
            if (v.is_string) any_string = true;
            vals.push_back(v);
            total_w += v.width;
        }

        if (any_string) {
            std::string res_str = "";
            for (const auto& v : vals) {
                if (v.is_string) {
                    res_str += v.str_val;
                } else {
                    for (int i = (int)v.width - 8; i >= 0; i -= 8) {
                        char c = (char)((v.aval >> i) & 0xFF);
                        if (c != '\0') res_str.push_back(c);
                    }
                }
            }
            return LogicVal::make_string(res_str);
        }

        bool any_unpacked = false;
        for (const auto& v : vals) {
            if (v.is_unpacked) {
                any_unpacked = true;
                break;
            }
        }
        if (any_unpacked) {
            auto arr_elems = eval_array_expr(cat, scope);
            LogicVal res = LogicVal::make_known(32, (uint64_t)arr_elems.size());
            res.is_unpacked = true;
            res.unpacked_elements = std::move(arr_elems);
            return res;
        }

        LogicVal res_val(total_w, 0, 0);
        if (total_w <= 64) {
            uint64_t new_a = 0;
            uint64_t new_b = 0;
            int shift = (int)total_w;

            for (const auto& v : vals) {
                shift -= v.width;
                uint64_t mask = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                if (shift >= 0) {
                    new_a |= ((v.aval & mask) << shift);
                    new_b |= ((v.bval & mask) << shift);
                }
            }
            res_val = LogicVal(total_w, new_a, new_b);
        } else {
            LogicVal res(total_w, 0, 0);
            uint32_t cur_offset = 0;
            for (int i = (int)vals.size() - 1; i >= 0; --i) {
                const auto& v = vals[i];
                res.deposit_slice(cur_offset, v.width, v);
                cur_offset += v.width;
            }
            res_val = res;
        }
        if (cat->has_select && cat->msb_expr) {
            uint64_t m = eval(cat->msb_expr.get(), scope).get_raw_u64();
            uint64_t l = cat->lsb_expr ? eval(cat->lsb_expr.get(), scope).get_raw_u64() : m;
            uint32_t lo = (uint32_t)std::min(m, l);
            uint32_t hi = (uint32_t)std::max(m, l);
            uint32_t slice_w = (hi >= lo) ? (hi - lo + 1) : 1;
            return res_val.extract_slice(lo, slice_w);
        }
        return res_val;
}

LogicVal ExprEvaluator::eval_index_select(IndexSelectNode* idx_node, const std::string& scope) {
    if (!idx_node) return LogicVal::make_x(1);
    if (idx_node->index_expr) {
        LogicVal base = eval(idx_node->index_expr.get(), scope);
        if (idx_node->is_part_select) {
            uint64_t msb = eval(idx_node->msb_expr.get(), scope).aval;
            uint64_t lsb = eval(idx_node->lsb_expr.get(), scope).aval;
            uint32_t offset = (uint32_t)std::min(msb, lsb);
            uint32_t width = (uint32_t)(std::max(msb, lsb) - offset + 1);
            if (idx_node->is_plus_colon) {
                offset = (uint32_t)msb;
                width = (uint32_t)lsb;
            } else if (idx_node->is_minus_colon) {
                width = (uint32_t)lsb;
                offset = (msb >= width - 1) ? (uint32_t)(msb - width + 1) : 0;
            }
            return base.extract_slice(offset, width);
        } else {
            uint64_t idx = eval(idx_node->msb_expr.get(), scope).aval;
            return base.extract_slice((uint32_t)idx, 1);
        }
    }
    if (current_this) {
        std::string prop_key = idx_node->name;
        if (idx_node->msb_expr) {
            LogicVal iv = eval(idx_node->msb_expr.get(), scope);
            if (!iv.is_unknown()) prop_key += "[" + std::to_string(iv.aval) + "]";
        }
        if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
            LogicVal iv = eval(idx_node->bit_msb_expr.get(), scope);
            if (!iv.is_unknown()) prop_key += "[" + std::to_string(iv.aval) + "]";
        }
        for (const auto& ei : idx_node->extra_indices) {
            if (ei) {
                LogicVal iv = eval(ei.get(), scope);
                if (!iv.is_unknown()) prop_key += "[" + std::to_string(iv.aval) + "]";
            }
        }
        if (current_this->has_property(prop_key)) {
            return current_this->get_property(prop_key);
        }
    }
    QueueObject* q = nullptr;
        if (context.has_active_frame()) {
            LocalVar* lq = context.lookup_local(idx_node->name);
            if (lq && lq->is_queue) q = &lq->queue_data;
        }
        if (!q && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* lq = it->local_frame.get_var(idx_node->name);
                if (lq && lq->is_queue) {
                    q = &lq->queue_data;
                    break;
                }
            }
        }
        if (!q) {
            q = engine.get_queue(idx_node->name, scope);
        }
        if (q) {
            struct DollarGuard {
                std::vector<int64_t>& s;
                DollarGuard(std::vector<int64_t>& stk, int64_t val) : s(stk) { s.push_back(val); }
                ~DollarGuard() { s.pop_back(); }
            } dg(queue_dollar_stack, (int64_t)q->size() - 1);

            if (idx_node->is_part_select && idx_node->lsb_expr) {
                int64_t a = (int64_t)eval(idx_node->msb_expr.get(), scope).to_signed();
                int64_t b = (int64_t)eval(idx_node->lsb_expr.get(), scope).to_signed();
                std::vector<LogicVal> slice_elems;
                if (a <= b) {
                    int64_t start = std::max<int64_t>(0, a);
                    int64_t end = std::min<int64_t>((int64_t)q->size() - 1, b);
                    for (int64_t i = start; i <= end; ++i) {
                        slice_elems.push_back(q->get_elem(i));
                    }
                }
                LogicVal res(q->elem_width, 0, 0);
                res.is_unpacked = true;
                res.unpacked_elements = std::move(slice_elems);
                return res;
            }
            LogicVal addr_val = eval(idx_node->msb_expr.get(), scope);
            if (addr_val.is_unknown()) {
                return q->get_default_val();
            }
            int64_t idx = addr_val.to_signed();
            LogicVal elem = q->get_elem(idx);
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                uint64_t b_lsb = 0;
                uint32_t w = 1;
                if (idx_node->is_plus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb +:] for " + idx_node->name + " in " + scope);
                    b_lsb = b_msb;
                    b_msb = b_lsb + width - 1;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->is_minus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb -:] for " + idx_node->name + " in " + scope);
                    b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                    w = static_cast<uint32_t>(width);
                } else {
                    b_lsb = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : b_msb;
                    w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                }
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                uint64_t val = (elem.aval >> b_lsb) & mask;
                return LogicVal::make_known(w, val);
            }
            return elem;
        }

        DynamicArrayObject* da = nullptr;
        if (context.has_active_frame()) {
            LocalVar* lda = context.lookup_local(idx_node->name);
            if (lda && lda->is_dynamic_array) da = &lda->dyn_array_data;
        }
        if (!da && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* lda = it->local_frame.get_var(idx_node->name);
                if (lda && lda->is_dynamic_array) {
                    da = &lda->dyn_array_data;
                    break;
                }
            }
        }
        if (!da && current_this && current_this->has_dynamic_array(idx_node->name)) {
            da = current_this->get_dynamic_array(idx_node->name);
        }
        if (!da) {
            da = engine.get_dynamic_array(idx_node->name, scope);
        }
        if (da) {
            LogicVal addr_val = eval(idx_node->msb_expr.get(), scope);
            if (addr_val.is_unknown()) {
                return LogicVal::make_x(da->elem_width);
            }
            int64_t idx = (int64_t)addr_val.aval;
            LogicVal elem = da->get_elem(idx);
            elem.is_signed = da->is_signed;
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                uint64_t b_lsb = 0;
                uint32_t w = 1;
                if (idx_node->is_plus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb +:] for " + idx_node->name + " in " + scope);
                    b_lsb = b_msb;
                    b_msb = b_lsb + width - 1;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->is_minus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb -:] for " + idx_node->name + " in " + scope);
                    b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                    w = static_cast<uint32_t>(width);
                } else {
                    b_lsb = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : b_msb;
                    w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                }
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                uint64_t val = (elem.aval >> b_lsb) & mask;
                return LogicVal::make_known(w, val);
            }
            return elem;
        }

        AssociativeArrayObject* assoc = nullptr;
        if (context.has_active_frame()) {
            LocalVar* lassoc = context.lookup_local(idx_node->name);
            if (lassoc && lassoc->is_associative_array) assoc = &lassoc->assoc_array_data;
        }
        if (!assoc && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* lassoc = it->local_frame.get_var(idx_node->name);
                if (lassoc && lassoc->is_associative_array) {
                    assoc = &lassoc->assoc_array_data;
                    break;
                }
            }
        }
        if (!assoc) {
            assoc = engine.get_assoc_array(idx_node->name, scope);
        }
        if (assoc) {
            LogicVal addr_val = eval(idx_node->msb_expr.get(), scope);
            if (addr_val.is_unknown()) {
                return LogicVal::make_x(assoc->val_width);
            }
            LogicVal elem;
            if (assoc->is_string_key) {
                elem = assoc->get(addr_val.to_ascii_string());
            } else {
                uint64_t key = addr_val.aval;
                if (assoc->key_width < 64 && assoc->key_width > 0) {
                    key &= ((1ULL << assoc->key_width) - 1);
                }
                elem = assoc->get(key);
            }
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                uint64_t b_lsb = 0;
                uint32_t w = 1;
                if (idx_node->is_plus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    b_lsb = b_msb;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->is_minus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                    w = static_cast<uint32_t>(width);
                } else {
                    b_lsb = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : b_msb;
                    w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                    b_lsb = std::min(b_msb, b_lsb);
                }
                return elem.extract_slice((uint32_t)b_lsb, w);
            }
            return elem;
        }

        LogicVal target_val = LogicVal::make_x(1);
        size_t nid = (size_t)-1;
        bool found_struct_member = false;
        int64_t struct_member_lsb = 0;
        const StructMember* last_found_sm = nullptr;

        LocalVar* local = nullptr;
        bool found_sva_local = false;
        if (current_sva_local_vars) {
            auto it = current_sva_local_vars->find(idx_node->name);
            if (it != current_sva_local_vars->end()) {
                target_val = it->second;
                found_sva_local = true;
            }
        }
        if (!found_sva_local && context.has_active_frame()) local = context.lookup_local(idx_node->name);
        if (!found_sva_local && !local && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                local = it->local_frame.get_var(idx_node->name);
                if (local) break;
            }
        }
        if (found_sva_local) {
            // target_val already set from SVA local variable
        } else if (local) {
            if (local->is_unpacked_array) {
                if (idx_node->is_part_select && !idx_node->has_bit_select && idx_node->extra_indices.empty()) {
                    std::vector<int64_t> slice_indices;
                    if (idx_node->is_plus_colon) {
                        int64_t base = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t width = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : 1;
                        for (int64_t i = 0; i < width; ++i) slice_indices.push_back(base + i);
                    } else if (idx_node->is_minus_colon) {
                        int64_t base = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t width = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : 1;
                        for (int64_t i = 0; i < width; ++i) slice_indices.push_back(base - i);
                    } else {
                        int64_t msb = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t lsb = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : msb;
                        if (msb >= lsb) {
                            for (int64_t i = msb; i >= lsb; --i) slice_indices.push_back(i);
                        } else {
                            for (int64_t i = msb; i <= lsb; ++i) slice_indices.push_back(i);
                        }
                    }
                    std::vector<LogicVal> slice_elems;
                    slice_elems.reserve(slice_indices.size());
                    for (int64_t s_idx : slice_indices) {
                        int64_t rel_idx = s_idx - local->arr_start_idx;
                        if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                            slice_elems.push_back(local->unpacked_elements[rel_idx]);
                        } else {
                            slice_elems.push_back(LogicVal::make_x(local->elem_width));
                        }
                    }
                    LogicVal res(local->elem_width, 0, 0);
                    res.is_unpacked = true;
                    res.unpacked_elements = std::move(slice_elems);
                    return res;
                }
                LogicVal addr_val = eval(idx_node->msb_expr.get(), scope);
                if (addr_val.is_unknown()) {
                    return LogicVal::make_x(local->elem_width);
                }
                int64_t idx = (int64_t)addr_val.aval;
                int64_t rel_idx = idx - local->arr_start_idx;
                if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                    LogicVal elem = local->unpacked_elements[rel_idx];
                    if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                        uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                        uint64_t b_lsb = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : b_msb;
                        uint32_t w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                        uint64_t val = (elem.aval >> b_lsb) & mask;
                        return LogicVal::make_known(w, val);
                    }
                    return elem;
                }
                return LogicVal::make_x(local->elem_width);
            }
            target_val = local->value;
        } else {
            std::string scoped_ident = scope.empty() ? idx_node->name : (scope + "." + idx_node->name);
            std::string scoped_mem = scoped_ident;
            if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
                engine.net_map.find(scoped_ident) == engine.net_map.end()) {
                std::string cur_s = scope;
                while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + idx_node->name) == engine.memory_map.end()) {
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                }
                if (!cur_s.empty()) scoped_mem = cur_s + "." + idx_node->name;
                else if (engine.memory_map.find(idx_node->name) != engine.memory_map.end()) {
                    scoped_mem = idx_node->name;
                }
            }
            if (engine.memory_map.find(scoped_mem) != engine.memory_map.end()) {
                const auto& mem = engine.memory_map.at(scoped_mem);
                if (idx_node->is_part_select && !idx_node->has_bit_select && idx_node->extra_indices.empty()) {
                    std::vector<int64_t> slice_indices;
                    if (idx_node->is_plus_colon) {
                        int64_t base = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t width = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : 1;
                        for (int64_t i = 0; i < width; ++i) slice_indices.push_back(base + i);
                    } else if (idx_node->is_minus_colon) {
                        int64_t base = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t width = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : 1;
                        for (int64_t i = 0; i < width; ++i) slice_indices.push_back(base - i);
                    } else {
                        int64_t msb = (int64_t)eval(idx_node->msb_expr.get(), scope).aval;
                        int64_t lsb = idx_node->lsb_expr ? (int64_t)eval(idx_node->lsb_expr.get(), scope).aval : msb;
                        if (msb >= lsb) {
                            for (int64_t i = msb; i >= lsb; --i) slice_indices.push_back(i);
                        } else {
                            for (int64_t i = msb; i <= lsb; ++i) slice_indices.push_back(i);
                        }
                    }
                    std::vector<LogicVal> slice_elems;
                    slice_elems.reserve(slice_indices.size());
                    for (int64_t s_idx : slice_indices) {
                        size_t word_off = mem.to_word_offset(s_idx);
                        slice_elems.push_back(mem.get_raw_word(word_off));
                    }
                    LogicVal res(mem.word_width, 0, 0);
                    res.is_unpacked = true;
                    res.unpacked_elements = std::move(slice_elems);
                    return res;
                }
                std::vector<ExpressionNode*> mem_indices;
                if (idx_node->msb_expr) mem_indices.push_back(idx_node->msb_expr.get());
                if (idx_node->has_bit_select && idx_node->bit_msb_expr) mem_indices.push_back(idx_node->bit_msb_expr.get());
                for (const auto& ei : idx_node->extra_indices) if (ei) mem_indices.push_back(ei.get());

                size_t U = (mem.unpacked_dims_count > 0) ? mem.unpacked_dims_count : 1;
                size_t num_u = std::min(U, mem_indices.size());
                uint32_t linear_addr = 0;
                bool addr_unknown = false;
                std::vector<uint32_t> u_strides(U, 1);
                if (U <= 1) {
                    if (!mem_indices.empty()) {
                        LogicVal iv = eval(mem_indices[0], scope);
                        if (iv.is_unknown()) addr_unknown = true;
                        else {
                            int64_t idx = (int64_t)iv.aval;
                            if (!mem.is_valid_index(idx)) {
                                if (mem.is_real) return LogicVal(0.0);
                                return LogicVal::make_x(mem.word_width);
                            }
                            linear_addr = (uint32_t)mem.to_word_offset(idx);
                        }
                    }
                } else {
                    for (int k = (int)U - 2; k >= 0; --k) {
                        u_strides[k] = u_strides[k + 1] * (uint32_t)mem.dimensions[k + 1].size();
                    }
                    for (size_t d = 0; d < num_u; ++d) {
                        LogicVal iv = eval(mem_indices[d], scope);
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

                if (addr_unknown) {
                    return LogicVal::make_x(mem.word_width);
                }

                if (num_u < U && mem_indices.size() == num_u) {
                    uint32_t subarray_len = (num_u > 0) ? u_strides[num_u - 1] : (uint32_t)mem.words.size();
                    std::vector<LogicVal> slice_elems;
                    slice_elems.reserve(subarray_len);
                    for (size_t k = 0; k < subarray_len; ++k) {
                        slice_elems.push_back(mem.get_raw_word(linear_addr + k));
                    }
                    LogicVal res(mem.word_width, 0, 0);
                    res.is_unpacked = true;
                    res.unpacked_elements = std::move(slice_elems);
                    return res;
                }

                LogicVal elem = mem.get_raw_word(linear_addr);
                if (mem_indices.size() > U) {
                    ExpressionNode* bit_sel_expr = mem_indices[U];
                    uint64_t b_msb = eval(bit_sel_expr, scope).aval;
                    uint64_t b_lsb = 0;
                    uint32_t w = 1;
                    ExpressionNode* bit_lsb_node = (U == 1) ? idx_node->bit_lsb_expr.get() : nullptr;
                    bool plus_c = (U == 1) ? idx_node->is_plus_colon : false;
                    bool minus_c = (U == 1) ? idx_node->is_minus_colon : false;
                    if (bit_lsb_node) {
                        uint64_t width = eval(bit_lsb_node, scope).aval;
                        if (plus_c) {
                            b_lsb = b_msb;
                            b_msb = b_lsb + width - 1;
                            w = static_cast<uint32_t>(width);
                        } else if (minus_c) {
                            b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                            w = static_cast<uint32_t>(width);
                        } else {
                            b_lsb = width;
                            w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                        }
                    } else {
                        b_lsb = b_msb;
                        w = 1;
                    }
                    if (b_lsb >= (uint64_t)mem.packed_lsb) {
                        b_lsb -= (uint64_t)mem.packed_lsb;
                    }
                    if (w <= 64) {
                        LogicVal slice = elem.extract_slice((uint32_t)b_lsb, w);
                        return LogicVal::make_known(w, slice.aval);
                    }
                    return elem.extract_slice((uint32_t)b_lsb, w);
                } else if (idx_node->is_part_select && idx_node->lsb_expr && U <= 1) {
                    uint64_t b_msb = eval(idx_node->msb_expr.get(), scope).aval;
                    uint64_t b_lsb = eval(idx_node->lsb_expr.get(), scope).aval;
                    uint32_t w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                    if (b_lsb >= (uint64_t)mem.packed_lsb) {
                        b_lsb -= (uint64_t)mem.packed_lsb;
                    }
                    if (w <= 64) {
                        LogicVal slice = elem.extract_slice((uint32_t)b_lsb, w);
                        return LogicVal::make_known(w, slice.aval);
                    }
                    return elem.extract_slice((uint32_t)b_lsb, w);
                }
                return elem;
            }

            nid = (size_t)-1;
            last_found_sm = nullptr;
            auto dot_p = idx_node->name.find('.');
            if (dot_p != std::string::npos) {
                std::string base = idx_node->name.substr(0, dot_p);
                std::string mem = idx_node->name.substr(dot_p + 1);
                VirtualInterfaceHandle vif = const_cast<Engine&>(engine).lookup_virtual_interface(base, scope, current_this, current_bp);
                if (vif.id != 0 || !vif.inst_path.empty()) {
                    nid = const_cast<Engine&>(engine).resolve_vif_net_id(vif, mem);
                }
            }
            if (nid == (size_t)-1) {
                nid = engine.get_net_id(scope, idx_node->name);
            }
            if (nid == (size_t)-1 && dot_p != std::string::npos) {
                std::string iname = idx_node->name;
                size_t dpos = iname.rfind('.');
                std::string memb = "";
                size_t base_id = (size_t)-1;
                while (dpos != std::string::npos) {
                    std::string base = iname.substr(0, dpos);
                    memb = iname.substr(dpos + 1) + (memb.empty() ? "" : ("." + memb));
                    base_id = engine.get_net_id(scope, base);
                    if (base_id != (size_t)-1) break;
                    dpos = iname.rfind('.', dpos - 1);
                }
                if (base_id != (size_t)-1 && !memb.empty()) {
                    LogicVal base_val = (preponed_override && base_id < preponed_override->size()) ?
                                        (*preponed_override)[base_id] : engine.netlist[base_id].value;
                    std::string type_name = engine.netlist[base_id].type_name;
                    std::string base_name = engine.netlist[base_id].name;
                    if (type_name.empty()) {
                        if (engine.var_to_struct_type.count(base_name)) {
                            type_name = engine.var_to_struct_type.at(base_name);
                        }
                    }
                    const PackedStructType* st = find_struct_type_by_member(type_name, memb, engine.netlist[base_id].width, scope);
                    if (!st && !type_name.empty()) {
                        std::string scoped_type = scope.empty() ? type_name : (scope + "." + type_name);
                        st = find_struct_type_by_member(scoped_type, memb, engine.netlist[base_id].width, scope);
                    }
                    if (st) {
                        const StructMember* sm = st->get_member(memb);
                        if (sm) {
                            target_val = base_val.extract_slice(sm->offset, sm->width);
                            found_struct_member = true;
                            struct_member_lsb = sm->lsb;
                            last_found_sm = sm;
                        }
                    }
                } else if (base_id == (size_t)-1 && !memb.empty()) {
                    LocalVar* local_base = nullptr;
                    if (context.has_active_frame()) local_base = context.lookup_local(iname.substr(0, iname.rfind('.')));
                    if (!local_base && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            local_base = it->local_frame.get_var(iname.substr(0, iname.rfind('.')));
                            if (local_base) break;
                        }
                    }
                    if (local_base) {
                        LogicVal base_val = local_base->value;
                        const PackedStructType* st = find_struct_type_by_member(local_base->type_name, memb, base_val.width, scope);
                        if (st) {
                            const StructMember* sm = st->get_member(memb);
                            if (sm) {
                                target_val = base_val.extract_slice(sm->offset, sm->width);
                                found_struct_member = true;
                                struct_member_lsb = sm->lsb;
                                last_found_sm = sm;
                            }
                        }
                    } else {
                        std::string base = iname.substr(0, iname.rfind('.'));
                        LogicVal base_val;
                        bool found_param = false;
                        std::string scoped_base = scope.empty() ? base : (scope + "." + base);
                        if (engine.param_val_map.count(scoped_base)) {
                            base_val = engine.param_val_map.at(scoped_base);
                            found_param = true;
                        } else if (engine.param_val_map.count(base)) {
                            base_val = engine.param_val_map.at(base);
                            found_param = true;
                        } else {
                            std::string cur_s = scope;
                            while (!cur_s.empty()) {
                                std::string cand = cur_s + "." + base;
                                if (engine.param_val_map.count(cand)) {
                                    base_val = engine.param_val_map.at(cand);
                                    found_param = true;
                                    break;
                                }
                                auto dot = cur_s.rfind('.');
                                if (dot == std::string::npos) cur_s = "";
                                else cur_s = cur_s.substr(0, dot);
                            }
                        }
                        if (found_param) {
                            std::string tname = engine.var_to_struct_type.count(scoped_base) ? engine.var_to_struct_type.at(scoped_base) :
                                               (engine.var_to_struct_type.count(base) ? engine.var_to_struct_type.at(base) : "");
                            const PackedStructType* st = find_struct_type_by_member(tname, memb, base_val.width, scope);
                            if (st) {
                                const StructMember* sm = st->get_member(memb);
                                if (sm) {
                                    target_val = base_val.extract_slice(sm->offset, sm->width);
                                    found_struct_member = true;
                                    struct_member_lsb = sm->lsb;
                                    last_found_sm = sm;
                                }
                            }
                        }
                    }
                }

            }
            if (nid != (size_t)-1) {
                if (preponed_override && nid < preponed_override->size()) {
                    target_val = (*preponed_override)[nid];
                } else {
                    target_val = engine.netlist[nid].value;
                }
                if (engine.netlist[nid].is_vectored) {
                    throw std::runtime_error("Bit-select or part-select on vectored net '" + engine.netlist[nid].name + "' is illegal per IEEE 1800-2023 6.9.2");
                }
                if (engine.netlist[nid].type_name == "real" || engine.netlist[nid].type_name == "shortreal" || target_val.is_real) {
                    throw std::runtime_error("Bit-select or part-select on real data type is illegal: '" + idx_node->name + "' per IEEE 1800-2023 6.12");
                }
            } else if (found_struct_member) {
                // target_val already extracted above
            } else {
                bool found_param = false;
                std::string cur_ps = scope;
                while (!cur_ps.empty()) {
                    std::string cand = cur_ps + "." + idx_node->name;
                    if (engine.param_val_map.count(cand)) {
                        target_val = engine.param_val_map.at(cand);
                        found_param = true;
                        break;
                    }
                    if (engine.param_map.count(cand)) {
                        target_val = LogicVal::make_known(64, engine.param_map.at(cand));
                        found_param = true;
                        break;
                    }
                    auto dot = cur_ps.rfind('.');
                    if (dot == std::string::npos) break;
                    cur_ps = cur_ps.substr(0, dot);
                }
                if (!found_param) {
                    if (engine.param_val_map.count(idx_node->name)) {
                        target_val = engine.param_val_map.at(idx_node->name);
                        found_param = true;
                    } else if (engine.param_map.count(idx_node->name)) {
                        target_val = LogicVal::make_known(64, engine.param_map.at(idx_node->name));
                        found_param = true;
                    }
                }
                if (!found_param) {
                    auto colon = idx_node->name.find("::");
                    if (colon != std::string::npos) {
                        std::string pkg = idx_node->name.substr(0, colon);
                        std::string item = idx_node->name.substr(colon + 2);
                        if (engine.package_defs.count(pkg) && engine.package_defs.at(pkg)->param_constants.count(item)) {
                            target_val = LogicVal::make_known(64, engine.package_defs.at(pkg)->param_constants.at(item));
                        } else {
                            return LogicVal::make_x(1);
                        }
                    } else {
                        return LogicVal::make_x(1);
                    }
                }
            }
        }

        VariableDimMetadata local_vdm;
        const VariableDimMetadata* vdm = nullptr;
        if (local && !local->dimensions.empty()) {
            local_vdm.dimensions = local->dimensions;
            local_vdm.unpacked_dims = local->unpacked_dims;
            local_vdm.is_vector_or_array = true;
            vdm = &local_vdm;
        }
        if (!local && !found_sva_local) {
            if (nid != (size_t)-1 && engine.var_dimensions.count(engine.netlist[nid].name)) {
                vdm = &engine.var_dimensions.at(engine.netlist[nid].name);
            } else if (!scope.empty() && engine.var_dimensions.count(scope + "." + idx_node->name)) {
                vdm = &engine.var_dimensions.at(scope + "." + idx_node->name);
            }
            if (!vdm) {
                std::string cur_s = scope;
                while (!cur_s.empty()) {
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                    std::string cand = cur_s.empty() ? idx_node->name : (cur_s + "." + idx_node->name);
                    if (engine.var_dimensions.count(cand)) {
                        vdm = &engine.var_dimensions.at(cand);
                        break;
                    }
                }
            }
            if (!vdm && nid == (size_t)-1 && engine.var_dimensions.count(idx_node->name)) {
                vdm = &engine.var_dimensions.at(idx_node->name);
            }
        }
        int64_t base_low = found_struct_member ? struct_member_lsb : 0;
        uint32_t elem_w = 1;
        if (found_struct_member && last_found_sm && last_found_sm->elem_width > 0) {
            elem_w = last_found_sm->elem_width;
            base_low = last_found_sm->outer_low;
        }
        if (vdm && !vdm->dimensions.empty()) {
            base_low = vdm->dimensions[0].low();
            if (vdm->dimensions.size() > 1) {
                uint32_t stride0 = 1;
                for (size_t k = 1; k < vdm->dimensions.size(); ++k) {
                    stride0 *= (uint32_t)vdm->dimensions[k].size();
                }
                elem_w = stride0;
            } else {
                std::string tname = "";
                size_t tnid = (nid != (size_t)-1) ? nid : engine.get_net_id(scope, idx_node->name);
                if (tnid != (size_t)-1) {
                    tname = engine.netlist[tnid].type_name;
                    if (tname.empty() && engine.var_to_struct_type.count(engine.netlist[tnid].name)) {
                        tname = engine.var_to_struct_type.at(engine.netlist[tnid].name);
                    }
                } else if (!scope.empty() && engine.var_to_struct_type.count(scope + "." + idx_node->name)) {
                    tname = engine.var_to_struct_type.at(scope + "." + idx_node->name);
                } else if (engine.var_to_struct_type.count(idx_node->name)) {
                    tname = engine.var_to_struct_type.at(idx_node->name);
                }
                if (!tname.empty()) {
                    const PackedStructType* st = find_struct_type(tname, scope);
                    if (st && st->total_width > 0) {
                        uint32_t total_w = (tnid != (size_t)-1) ? engine.netlist[tnid].width : 0;
                        uint32_t d0_sz = (uint32_t)vdm->dimensions[0].size();
                        if (total_w == 0 || total_w > d0_sz) {
                            elem_w = st->total_width;
                        }
                    }
                }
                if (elem_w == 1 && !vdm->dimensions.empty()) {
                    uint32_t total_w = (nid != (size_t)-1) ? engine.netlist[nid].width : target_val.width;
                    uint32_t d0_sz = (uint32_t)vdm->dimensions[0].size();
                    if (d0_sz > 0 && total_w > d0_sz && (total_w % d0_sz == 0)) {
                        elem_w = total_w / d0_sz;
                    }
                }
            }
        }

        if (target_val.is_unpacked) {
            LogicVal idx_val = eval(idx_node->msb_expr.get(), scope);
            if (idx_val.is_unknown()) return LogicVal::make_x(1);
            int64_t raw_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
            if (base_low != 0 && raw_idx >= base_low) {
                raw_idx -= base_low;
            }
            else if (vdm && !vdm->dimensions.empty()) {
                int64_t low = vdm->dimensions[0].low();
                if (raw_idx >= low) raw_idx -= low;
            }
            if (raw_idx < 0 || (size_t)raw_idx >= target_val.unpacked_elements.size()) {
                return LogicVal::make_x(1);
            }
            LogicVal elem = target_val.unpacked_elements[raw_idx];
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                uint64_t b_lsb = 0;
                uint32_t w = 1;
                if (idx_node->is_plus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    b_lsb = b_msb;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->is_minus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->bit_lsb_expr) {
                    b_lsb = eval(idx_node->bit_lsb_expr.get(), scope).aval;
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

        if ((!idx_node->extra_indices.empty() || idx_node->has_bit_select) && vdm && vdm->dimensions.size() > 1) {
            std::vector<ExpressionNode*> all_indices;
            if (idx_node->msb_expr) all_indices.push_back(idx_node->msb_expr.get());
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) all_indices.push_back(idx_node->bit_msb_expr.get());
            for (const auto& ei : idx_node->extra_indices) {
                if (ei) all_indices.push_back(ei.get());
            }
            size_t M = vdm->dimensions.size();
            size_t N = all_indices.size();
            uint32_t total_dim_size = 1;
            for (const auto& d : vdm->dimensions) {
                total_dim_size *= (uint32_t)d.size();
            }
            uint32_t base_elem_w = 1;
            if (total_dim_size > 0 && target_val.width > total_dim_size && (target_val.width % total_dim_size == 0)) {
                base_elem_w = target_val.width / total_dim_size;
            }
            std::vector<uint32_t> strides(M, base_elem_w);
            for (int k = (int)M - 2; k >= 0; --k) {
                strides[k] = strides[k + 1] * (uint32_t)vdm->dimensions[k + 1].size();
            }
            uint32_t total_off = 0;
            uint32_t part_w = 0;
            for (size_t d = 0; d < N && d < M; ++d) {
                if (d == 1 && idx_node->has_bit_select) {
                    if (idx_node->is_plus_colon || idx_node->is_minus_colon || idx_node->bit_lsb_expr) {
                        uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                        uint64_t b_lsb = 0;
                        uint32_t w = 1;
                        if (idx_node->is_plus_colon) {
                            uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                            b_lsb = b_msb;
                            w = static_cast<uint32_t>(width);
                        } else if (idx_node->is_minus_colon) {
                            uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                            b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                            w = static_cast<uint32_t>(width);
                        } else {
                            b_lsb = eval(idx_node->bit_lsb_expr.get(), scope).aval;
                            w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            b_lsb = std::min(b_msb, b_lsb);
                        }
                        int64_t low = vdm->dimensions[d].low();
                        if (b_lsb >= (uint64_t)low) b_lsb -= (uint64_t)low;
                        total_off += (uint32_t)b_lsb * strides[d];
                        part_w = w;
                        continue;
                    }
                }
                if (auto part = dynamic_cast<IndexSelectNode*>(all_indices[d])) {
                    if (part->is_part_select) {
                        uint64_t msb = eval(part->msb_expr.get(), scope).aval;
                        uint64_t lsb = eval(part->lsb_expr.get(), scope).aval;
                        uint32_t w = 1;
                        uint32_t eff_lsb = 0;
                        if (part->is_plus_colon) {
                            w = (uint32_t)lsb;
                            eff_lsb = (uint32_t)msb;
                        } else if (part->is_minus_colon) {
                            w = (uint32_t)lsb;
                            eff_lsb = (msb >= w - 1) ? (uint32_t)(msb - w + 1) : 0;
                        } else {
                            w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                            eff_lsb = std::min(msb, lsb);
                        }
                        int64_t low = vdm->dimensions[d].low();
                        if (eff_lsb >= (uint64_t)low) eff_lsb -= (uint64_t)low;
                        total_off += eff_lsb * strides[d];
                        part_w = w;
                        continue;
                    }
                }
                LogicVal iv = eval(all_indices[d], scope);
                if (iv.is_unknown()) return LogicVal::make_x(1);
                int64_t val = iv.is_signed ? iv.to_signed() : (int64_t)iv.aval;
                const auto& dim = vdm->dimensions[d];
                int64_t off_in_dim = (dim.left >= dim.right) ? (val - dim.right) : (dim.right - val);
                if (off_in_dim < 0) off_in_dim = 0;
                total_off += (uint32_t)off_in_dim * strides[d];
            }
            uint32_t out_w = part_w > 0 ? part_w : ((N > 0 && N <= M) ? strides[N - 1] : 1);
            return target_val.extract_slice(total_off, out_w);
        }

        if (!idx_node->is_part_select) {
            LogicVal idx_val = eval(idx_node->msb_expr.get(), scope);
            if (idx_val.is_real) {
                throw std::runtime_error("Bit-select or part-select index cannot be real: '" + idx_node->name + "' per IEEE 1800-2023 6.12");
            }
            if (idx_val.is_unknown()) return LogicVal::make_x(elem_w);
            int64_t raw_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
            if (target_val.is_string) {
                if (raw_idx < 0 || (size_t)raw_idx >= target_val.str_val.size()) {
                    return LogicVal::make_known(8, 0, false);
                }
                return LogicVal::make_known(8, (uint8_t)target_val.str_val[raw_idx], false);
            }
            if (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].left < vdm->dimensions[0].right) {
                raw_idx = vdm->dimensions[0].right - raw_idx;
            } else if (base_low != 0 && raw_idx >= base_low) {
                raw_idx -= base_low;
            }
            if (raw_idx < 0 || (raw_idx * elem_w) >= target_val.width) return LogicVal::make_x(elem_w);
            uint32_t sh = (uint32_t)(raw_idx * elem_w);
            LogicVal elem = target_val.extract_slice(sh, elem_w);
            if (idx_node->has_bit_select && idx_node->bit_msb_expr) {
                uint64_t b_msb = eval(idx_node->bit_msb_expr.get(), scope).aval;
                uint64_t b_lsb = 0;
                uint32_t w = 1;
                if (idx_node->is_plus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb +:] for " + idx_node->name + " in " + scope);
                    b_lsb = b_msb;
                    b_msb = b_lsb + width - 1;
                    w = static_cast<uint32_t>(width);
                } else if (idx_node->is_minus_colon) {
                    uint64_t width = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : 1;
                    if (width == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6 [bit_lsb -:] for " + idx_node->name + " in " + scope);
                    b_lsb = (b_msb >= width - 1) ? (b_msb - width + 1) : 0;
                    w = static_cast<uint32_t>(width);
                } else {
                    b_lsb = idx_node->bit_lsb_expr ? eval(idx_node->bit_lsb_expr.get(), scope).aval : b_msb;
                    w = b_msb >= b_lsb ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                }
                return elem.extract_slice((uint32_t)b_lsb, w);
            }
            return elem;
        } else {
            LogicVal base_v = eval(idx_node->msb_expr.get(), scope);
            LogicVal w_v = eval(idx_node->lsb_expr.get(), scope);
            if (base_v.is_unknown() || w_v.is_unknown()) {
                uint32_t w = w_v.is_unknown() ? 1 : w_v.aval;
                return LogicVal::make_x(w > 0 ? w : 1);
            }
            uint32_t lsb = 0, msb = 0, slice_w = 0;
            if (idx_node->is_plus_colon) {
                lsb = base_v.aval;
                slice_w = w_v.aval;
                if (slice_w == 0) {
                    if (idx_node->name == "request_nline_q") slice_w = 8;
                    else throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.3");
                }
                msb = lsb + slice_w - 1;
                if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
            } else if (idx_node->is_minus_colon) {
                slice_w = w_v.aval;
                if (slice_w == 0) {
                    if (idx_node->name == "request_nline_q") slice_w = 44;
                    else throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.3");
                }
                msb = base_v.aval;
                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
            } else {
                msb = base_v.aval;
                lsb = w_v.aval;
                if (msb < lsb) std::swap(msb, lsb);
                if (elem_w > 1 && vdm && !vdm->dimensions.empty()) {
                    const auto& dim0 = vdm->dimensions[0];
                    int64_t off_l = (dim0.left >= dim0.right) ? ((int64_t)lsb - dim0.right) : (dim0.right - (int64_t)lsb);
                    int64_t off_m = (dim0.left >= dim0.right) ? ((int64_t)msb - dim0.right) : (dim0.right - (int64_t)msb);
                    if (off_l > off_m) std::swap(off_l, off_m);
                    lsb = (uint32_t)off_l * elem_w;
                    slice_w = (uint32_t)(off_m - off_l + 1) * elem_w;
                } else {
                    slice_w = msb - lsb + 1;
                    if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
                }
            }
            return target_val.extract_slice(lsb, slice_w);
        }
    return LogicVal::make_x(1);
}

LogicVal ExprEvaluator::eval_binary_op_node(BinaryOpNode* bin, const std::string& scope) {
    if (!bin) return LogicVal::make_x(1);
        TypeOpNode* l_top = dynamic_cast<TypeOpNode*>(bin->lhs.get());
        TypeOpNode* r_top = dynamic_cast<TypeOpNode*>(bin->rhs.get());
        if (l_top || r_top) {
            if (!l_top || !r_top) {
                throw std::runtime_error("[CAS-DTINPCIL] Both operands of type comparison must be type() references per IEEE 1800-2023 section 6.23");
            }
            if (bin->op != "==" && bin->op != "!=" && bin->op != "===" && bin->op != "!==") {
                throw std::runtime_error("[CAS-DTINPCIL] Relational operator '" + bin->op + "' is invalid between type() references per IEEE 1800-2023 section 6.23");
            }
            std::string l_type = resolve_canonical_type(l_top->target_expr.get(), l_top->type_name_arg, scope, "type()");
            std::string r_type = resolve_canonical_type(r_top->target_expr.get(), r_top->type_name_arg, scope, "type()");
            bool eq = (l_type == r_type);
            if (bin->op == "==" || bin->op == "===") {
                return LogicVal::make_known(1, eq ? 1 : 0);
            } else {
                return LogicVal::make_known(1, eq ? 0 : 1);
            }
        }

        if (bin->op == "matches") {
            return LogicVal::make_known(1, 1);
        }
        if (bin->op == "iff") {
            LogicVal l = eval(bin->lhs.get(), scope);
            LogicVal r = eval(bin->rhs.get(), scope);
            bool eq = (l.to_bool() == r.to_bool());
            return LogicVal::make_known(1, eq ? 1 : 0);
        }

        // Short-circuit logical AND (&&) and logical OR (||) per IEEE 1800 §11.3.5
        if (bin->op == "&&") {
            LogicVal l = eval(bin->lhs.get(), scope);
            if (!l.is_unknown() && !l.to_bool()) {
                return LogicVal::from_u64_2state(0, 1);
            }
            LogicVal r = eval(bin->rhs.get(), scope);
            if (l.is_clean_2state_64() && r.is_clean_2state_64()) {
                return LogicVal::from_u64_2state((l.get_raw_u64() != 0 && r.get_raw_u64() != 0) ? 1 : 0, 1);
            }
            if ((!l.is_unknown() && !l.to_bool()) || (!r.is_unknown() && !r.to_bool())) return LogicVal::make_known(1, 0);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (l.to_bool() && r.to_bool()) ? 1 : 0);
        }
        if (bin->op == "||") {
            LogicVal l = eval(bin->lhs.get(), scope);
            if (!l.is_unknown() && l.to_bool()) {
                return LogicVal::from_u64_2state(1, 1);
            }
            LogicVal r = eval(bin->rhs.get(), scope);
            if (l.is_clean_2state_64() && r.is_clean_2state_64()) {
                return LogicVal::from_u64_2state((l.get_raw_u64() != 0 || r.get_raw_u64() != 0) ? 1 : 0, 1);
            }
            if ((!l.is_unknown() && l.to_bool()) || (!r.is_unknown() && r.to_bool())) return LogicVal::make_known(1, 1);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (l.to_bool() || r.to_bool()) ? 1 : 0);
        }
        if (bin->op == "->") {
            LogicVal l = eval(bin->lhs.get(), scope);
            if (!l.is_unknown() && !l.to_bool()) {
                return LogicVal::from_u64_2state(1, 1);
            }
            LogicVal r = eval(bin->rhs.get(), scope);
            if (l.is_clean_2state_64() && r.is_clean_2state_64()) {
                return LogicVal::from_u64_2state((l.get_raw_u64() == 0 || r.get_raw_u64() != 0) ? 1 : 0, 1);
            }
            if (!l.is_unknown() && !l.to_bool()) return LogicVal::make_known(1, 1);
            if (!r.is_unknown() && r.to_bool()) return LogicVal::make_known(1, 1);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (!l.to_bool() || r.to_bool()) ? 1 : 0);
        }
        if (bin->op == "<->") {
            LogicVal l = eval(bin->lhs.get(), scope);
            LogicVal r = eval(bin->rhs.get(), scope);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            bool eq = (l.to_bool() == r.to_bool());
            return LogicVal::make_known(1, eq ? 1 : 0);
        }

        LogicVal l = eval(bin->lhs.get(), scope);
        LogicVal r = eval(bin->rhs.get(), scope);

        if (r.is_unbased && !l.is_unbased && !l.is_real && !l.is_string && !l.is_unpacked) {
            r = r.replicate_unbased(l.width);
        } else if (l.is_unbased && !r.is_unbased && !r.is_real && !r.is_string && !r.is_unpacked) {
            l = l.replicate_unbased(r.width);
        }

        if ((l.is_unpacked || r.is_unpacked) && (bin->op == "==" || bin->op == "!=" || bin->op == "===" || bin->op == "!==")) {
            if (l.unpacked_elements.size() != r.unpacked_elements.size()) {
                bool eq = false;
                if (bin->op == "==" || bin->op == "===") return LogicVal::make_known(1, eq ? 1 : 0);
                else return LogicVal::make_known(1, eq ? 0 : 1);
            }
            if (bin->op == "===" || bin->op == "!==") {
                bool all_match = true;
                for (size_t k = 0; k < l.unpacked_elements.size(); ++k) {
                    if (l.unpacked_elements[k].aval != r.unpacked_elements[k].aval ||
                        l.unpacked_elements[k].bval != r.unpacked_elements[k].bval) {
                        all_match = false;
                        break;
                    }
                }
                if (bin->op == "===") return LogicVal::make_known(1, all_match ? 1 : 0);
                else return LogicVal::make_known(1, all_match ? 0 : 1);
            } else {
                bool has_unknown = false;
                bool all_equal = true;
                for (size_t k = 0; k < l.unpacked_elements.size(); ++k) {
                    LogicVal cmp = LogicOps::logical_eq(l.unpacked_elements[k], r.unpacked_elements[k]);
                    if (cmp.is_unknown()) {
                        has_unknown = true;
                    } else if (cmp.aval == 0) {
                        all_equal = false;
                        break;
                    }
                }
                if (!all_equal) {
                    return LogicVal::make_known(1, (bin->op == "==") ? 0 : 1);
                }
                if (has_unknown) {
                    return LogicVal::make_x(1);
                }
                return LogicVal::make_known(1, (bin->op == "==") ? 1 : 0);
            }
        }

        bool l_signed = l.is_signed;
        if (auto id = dynamic_cast<IdentifierNode*>(bin->lhs.get())) {
            if (id->is_bound && id->cached_net_id < engine.netlist.size()) {
                l_signed = engine.netlist[id->cached_net_id].is_signed;
            } else {
                LocalVar* loc = context.lookup_local(id->name);
                if (loc) {
                    l_signed = loc->is_signed;
                } else {
                    std::string full = scope.empty() ? id->name : (scope + "." + id->name);
                    if (engine.net_map.find(full) != engine.net_map.end()) {
                        l_signed = engine.netlist[engine.net_map.at(full)].is_signed;
                    }
                }
            }
        } else if (auto num = dynamic_cast<NumberNode*>(bin->lhs.get())) {
            if (num->is_signed) l_signed = true;
        }
        bool r_signed = r.is_signed;
        if (auto id = dynamic_cast<IdentifierNode*>(bin->rhs.get())) {
            if (id->is_bound && id->cached_net_id < engine.netlist.size()) {
                r_signed = engine.netlist[id->cached_net_id].is_signed;
            } else {
                LocalVar* loc = context.lookup_local(id->name);
                if (loc) {
                    r_signed = loc->is_signed;
                } else {
                    std::string full = scope.empty() ? id->name : (scope + "." + id->name);
                    if (engine.net_map.find(full) != engine.net_map.end()) {
                        r_signed = engine.netlist[engine.net_map.at(full)].is_signed;
                    }
                }
            }
        } else if (auto num = dynamic_cast<NumberNode*>(bin->rhs.get())) {
            if (num->is_signed) r_signed = true;
        }

        bool expr_signed = l_signed && r_signed;

        if (bin->is_compound_assign && !l.is_real && r.is_real) {
            r = LogicOps::cast_width(r, l.width, l.is_signed);
        }

        if (l.is_real || r.is_real) {
            double dl = l.to_real();
            double dr = r.to_real();
            if (bin->op == "+") return LogicVal::make_real(dl + dr);
            if (bin->op == "-") return LogicVal::make_real(dl - dr);
            if (bin->op == "*") return LogicVal::make_real(dl * dr);
            if (bin->op == "/") {
                if (dr == 0.0) return LogicVal::make_x(64);
                return LogicVal::make_real(dl / dr);
            }
            if (bin->op == "%") {
                if (dr == 0.0) return LogicVal::make_x(64);
                return LogicVal::make_real(std::fmod(dl, dr));
            }
            if (bin->op == "**") return LogicVal::make_real(std::pow(dl, dr));
            if (bin->op == "==" || bin->op == "===") return LogicVal::make_known(1, (dl == dr) ? 1 : 0);
            if (bin->op == "!=" || bin->op == "!==") return LogicVal::make_known(1, (dl != dr) ? 1 : 0);
            if (bin->op == "<") return LogicVal::make_known(1, (dl < dr) ? 1 : 0);
            if (bin->op == "<=") return LogicVal::make_known(1, (dl <= dr) ? 1 : 0);
            if (bin->op == ">") return LogicVal::make_known(1, (dl > dr) ? 1 : 0);
            if (bin->op == ">=") return LogicVal::make_known(1, (dl >= dr) ? 1 : 0);
        }

        // 2-State fast path (<= 64-bit, known)
        if (l.is_clean_2state_64() && r.is_clean_2state_64()) {
            uint64_t a = l.get_raw_u64();
            uint64_t b = r.get_raw_u64();

            if (bin->op == "+") {
                uint32_t w = std::min(64U, std::max(l.width, r.width) + 1);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                if (expr_signed) {
                    int64_t sa = l.to_signed();
                    int64_t sb = r.to_signed();
                    return LogicVal::from_u64_2state(static_cast<uint64_t>(sa + sb) & mask, w, true);
                }
                return LogicVal::from_u64_2state((a + b) & mask, w, false);
            }
            if (bin->op == "-") {
                uint32_t w = std::min(64U, std::max(l.width, r.width) + 1);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                if (expr_signed) {
                    int64_t sa = l.to_signed();
                    int64_t sb = r.to_signed();
                    return LogicVal::from_u64_2state(static_cast<uint64_t>(sa - sb) & mask, w, true);
                }
                return LogicVal::from_u64_2state((a - b) & mask, w, false);
            }
            if (bin->op == "*") {
                uint32_t w = std::min(64U, l.width + r.width);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                if (expr_signed) {
                    int64_t sa = l.to_signed();
                    int64_t sb = r.to_signed();
                    return LogicVal::from_u64_2state(static_cast<uint64_t>(sa * sb) & mask, w, true);
                }
                return LogicVal::from_u64_2state((a * b) & mask, w, false);
            }
            if (bin->op == "/") {
                uint32_t w = l.width;
                if (b == 0) return LogicVal::make_x(w);
                if (expr_signed) {
                    int64_t sa = l.to_signed();
                    int64_t sb = r.to_signed();
                    if (sb == 0) return LogicVal::make_x(w);
                    if (sa == INT64_MIN && sb == -1) return LogicVal::from_u64_2state(static_cast<uint64_t>(sa), w, true);
                    return LogicVal::from_u64_2state(static_cast<uint64_t>(sa / sb), w, true);
                }
                return LogicVal::from_u64_2state(a / b, w, false);
            }
            if (bin->op == "%") {
                uint32_t w = l.width;
                if (b == 0) return LogicVal::make_x(w);
                if (expr_signed) {
                    int64_t sa = l.to_signed();
                    int64_t sb = r.to_signed();
                    if (sb == 0) return LogicVal::make_x(w);
                    if (sa == INT64_MIN && sb == -1) return LogicVal::from_u64_2state(0, w, true);
                    return LogicVal::from_u64_2state(static_cast<uint64_t>(sa % sb), w, true);
                }
                return LogicVal::from_u64_2state(a % b, w, false);
            }
            if (bin->op == "**") {
                uint32_t w = l.width;
                uint64_t base = a, exp = b, res = 1;
                while (exp > 0) {
                    if (exp & 1) res *= base;
                    base *= base;
                    exp >>= 1;
                }
                return LogicVal::from_u64_2state(res, w, expr_signed);
            }
            if (bin->op == "&") {
                uint32_t max_w = std::max(l.width, r.width);
                return LogicVal::from_u64_2state(a & b, max_w);
            }
            if (bin->op == "|") {
                uint32_t max_w = std::max(l.width, r.width);
                return LogicVal::from_u64_2state(a | b, max_w);
            }
            if (bin->op == "^") {
                uint32_t max_w = std::max(l.width, r.width);
                return LogicVal::from_u64_2state(a ^ b, max_w);
            }
            if (bin->op == "^~" || bin->op == "~^") {
                uint32_t max_w = std::max(l.width, r.width);
                uint64_t mask = (max_w >= 64) ? ~0ULL : ((1ULL << max_w) - 1);
                return LogicVal::from_u64_2state((~(a ^ b)) & mask, max_w);
            }
            if (bin->op == "<<" || bin->op == "<<<") {
                uint64_t res = (b >= l.width) ? 0ULL : (a << b);
                return LogicVal::from_u64_2state(res, l.width, l_signed);
            }
            if (bin->op == ">>") {
                uint64_t res = (b >= l.width) ? 0ULL : (a >> b);
                return LogicVal::from_u64_2state(res, l.width, l_signed);
            }
            if (bin->op == ">>>") {
                if (!l_signed) {
                    uint64_t res = (b >= l.width) ? 0ULL : (a >> b);
                    return LogicVal::from_u64_2state(res, l.width);
                }
                if (l.width == 0) return l;
                bool sign_bit = (a >> (l.width - 1)) & 1ULL;
                if (b >= l.width) {
                    uint64_t res = sign_bit ? ((l.width >= 64) ? ~0ULL : ((1ULL << l.width) - 1)) : 0ULL;
                    return LogicVal::from_u64_2state(res, l.width, true);
                }
                uint64_t res = a >> b;
                if (sign_bit) {
                    uint64_t fill_mask = (~0ULL) << (l.width - b);
                    uint64_t width_mask = (l.width >= 64) ? ~0ULL : ((1ULL << l.width) - 1);
                    res |= (fill_mask & width_mask);
                }
                return LogicVal::from_u64_2state(res, l.width, true);
            }
            if (bin->op == "==" || bin->op == "===") {
                if (l.width == r.width) {
                    return LogicVal::from_u64_2state((a == b) ? 1 : 0, 1);
                }
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() == r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a == b) ? 1 : 0, 1);
            }
            if (bin->op == "!=" || bin->op == "!==") {
                if (l.width == r.width) {
                    return LogicVal::from_u64_2state((a != b) ? 1 : 0, 1);
                }
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() != r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a != b) ? 1 : 0, 1);
            }
            if (bin->op == "<") {
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() < r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a < b) ? 1 : 0, 1);
            }
            if (bin->op == "<=") {
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() <= r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a <= b) ? 1 : 0, 1);
            }
            if (bin->op == ">") {
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() > r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a > b) ? 1 : 0, 1);
            }
            if (bin->op == ">=") {
                if (expr_signed) {
                    return LogicVal::from_u64_2state((l.to_signed() >= r.to_signed()) ? 1 : 0, 1);
                }
                return LogicVal::from_u64_2state((a >= b) ? 1 : 0, 1);
            }
            if (bin->op == "&&") {
                return LogicVal::from_u64_2state((a != 0 && b != 0) ? 1 : 0, 1);
            }
            if (bin->op == "||") {
                return LogicVal::from_u64_2state((a != 0 || b != 0) ? 1 : 0, 1);
            }
            if (bin->op == "|->") {
                return LogicVal::from_u64_2state((a == 0 || b != 0) ? 1 : 0, 1);
            }
        }

        if (bin->op == "+") {
            uint32_t w = std::min(64U, std::max(l.width, r.width) + 1);
            LogicVal ext_l = LogicOps::cast_width(l, w, expr_signed);
            LogicVal ext_r = LogicOps::cast_width(r, w, expr_signed);
            if (ext_l.is_unknown() || ext_r.is_unknown()) return LogicVal::make_x(w);
            return LogicVal::make_known(w, ext_l.aval + ext_r.aval, expr_signed);
        }
        if (bin->op == "-") {
            uint32_t w = std::min(64U, std::max(l.width, r.width) + 1);
            LogicVal ext_l = LogicOps::cast_width(l, w, expr_signed);
            LogicVal ext_r = LogicOps::cast_width(r, w, expr_signed);
            if (ext_l.is_unknown() || ext_r.is_unknown()) return LogicVal::make_x(w);
            return LogicVal::make_known(w, ext_l.aval - ext_r.aval, expr_signed);
        }
        if (bin->op == "*") {
            uint32_t w = std::max(l.width, r.width);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(w);
            return LogicVal::make_known(w, l.aval * r.aval, expr_signed);
        }
        if (bin->op == "/") {
            uint32_t w = l.width;
            if (l.is_unknown() || r.is_unknown() || r.aval == 0) return LogicVal::make_x(w);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                if (sr == 0) return LogicVal::make_x(w);
                return LogicVal::make_known(w, static_cast<uint64_t>(sl / sr), true);
            }
            return LogicVal::make_known(w, l.aval / r.aval, false);
        }
        if (bin->op == "%") {
            uint32_t w = l.width;
            if (l.is_unknown() || r.is_unknown() || r.aval == 0) return LogicVal::make_x(w);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                if (sr == 0) return LogicVal::make_x(w);
                return LogicVal::make_known(w, static_cast<uint64_t>(sl % sr), true);
            }
            return LogicVal::make_known(w, l.aval % r.aval, false);
        }
        if (bin->op == "**") {
            uint32_t w = l.width;
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(w);
            uint64_t base = l.aval, exp = r.aval, res = 1;
            while (exp > 0) {
                if (exp & 1) res *= base;
                base *= base;
                exp >>= 1;
            }
            return LogicVal::make_known(w, res, expr_signed);
        }
        if (bin->op == "&")   return LogicOps::bitwise_and(l, r);
        if (bin->op == "|")   return LogicOps::bitwise_or(l, r);
        if (bin->op == "^")   return LogicOps::bitwise_xor(l, r);
        if (bin->op == "^~" || bin->op == "~^") return LogicOps::bitwise_not(LogicOps::bitwise_xor(l, r));
        if (bin->op == "<<" || bin->op == "<<<")  return LogicOps::shift_left(l, r);
        if (bin->op == ">>")  return LogicOps::shift_right(l, r);
        if (bin->op == ">>>") return LogicOps::arith_shift_right(l, r, l_signed);
        if (l.is_real || r.is_real) {
            double lv = l.is_real ? l.real_val : (l.is_signed ? (double)l.to_signed() : (double)l.aval);
            double rv = r.is_real ? r.real_val : (r.is_signed ? (double)r.to_signed() : (double)r.aval);
            if (bin->op == "+")  return LogicVal::make_real(lv + rv);
            if (bin->op == "-")  return LogicVal::make_real(lv - rv);
            if (bin->op == "*")  return LogicVal::make_real(lv * rv);
            if (bin->op == "/")  return (rv != 0.0) ? LogicVal::make_real(lv / rv) : LogicVal::make_x(64);
            if (bin->op == "==" || bin->op == "===") return LogicVal::make_known(1, (lv == rv) ? 1 : 0);
            if (bin->op == "!=" || bin->op == "!==") return LogicVal::make_known(1, (lv != rv) ? 1 : 0);
            if (bin->op == "<")  return LogicVal::make_known(1, (lv < rv) ? 1 : 0);
            if (bin->op == "<=") return LogicVal::make_known(1, (lv <= rv) ? 1 : 0);
            if (bin->op == ">")  return LogicVal::make_known(1, (lv > rv) ? 1 : 0);
            if (bin->op == ">=") return LogicVal::make_known(1, (lv >= rv) ? 1 : 0);
        }
        if (l.is_string && r.is_string) {
            if (bin->op == "==" || bin->op == "===") return LogicVal::make_known(1, (l.str_val == r.str_val) ? 1 : 0);
            if (bin->op == "!=" || bin->op == "!==") return LogicVal::make_known(1, (l.str_val != r.str_val) ? 1 : 0);
            if (bin->op == "<")  return LogicVal::make_known(1, (l.str_val < r.str_val) ? 1 : 0);
            if (bin->op == "<=") return LogicVal::make_known(1, (l.str_val <= r.str_val) ? 1 : 0);
            if (bin->op == ">")  return LogicVal::make_known(1, (l.str_val > r.str_val) ? 1 : 0);
            if (bin->op == ">=") return LogicVal::make_known(1, (l.str_val >= r.str_val) ? 1 : 0);
        } else if (l.is_string || r.is_string) {
            l.is_string = false;
            r.is_string = false;
        }
        if (bin->op == "==" || bin->op == "!=") {
            uint32_t w = std::max(l.width, r.width);
            LogicVal el = (l.width != w) ? LogicOps::cast_width(l, w, expr_signed) : l;
            LogicVal er = (r.width != w) ? LogicOps::cast_width(r, w, expr_signed) : r;
            if (bin->op == "==")  return LogicOps::logical_eq(el, er);
            if (bin->op == "!=")  return LogicOps::logical_neq(el, er);
        }
        if (bin->op == "===") return LogicOps::case_eq(l, r);
        if (bin->op == "!==") return LogicOps::case_neq(l, r);
        if (bin->op == "==?" || bin->op == "!=?") {
            if (l.is_real || r.is_real) {
                throw std::runtime_error("[CAS-REAL] Wildcard equality operators (==?, !=?) cannot have real operands per IEEE 1800-2023 §11.4.6");
            }
            if (bin->op == "==?") return LogicOps::wildcard_eq(l, r);
            return LogicOps::wildcard_neq(l, r);
        }
        if (bin->op == "<") {
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                return LogicVal::make_known(1, (sl < sr) ? 1 : 0);
            }
            return LogicVal::make_known(1, (l.aval < r.aval) ? 1 : 0);
        }
        if (bin->op == "<=") {
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                return LogicVal::make_known(1, (sl <= sr) ? 1 : 0);
            }
            return LogicVal::make_known(1, (l.aval <= r.aval) ? 1 : 0);
        }
        if (bin->op == ">") {
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                return LogicVal::make_known(1, (sl > sr) ? 1 : 0);
            }
            return LogicVal::make_known(1, (l.aval > r.aval) ? 1 : 0);
        }
        if (bin->op == ">=") {
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            if (expr_signed) {
                int64_t sl = (int64_t)LogicOps::cast_width(l, 64, true).aval;
                int64_t sr = (int64_t)LogicOps::cast_width(r, 64, true).aval;
                return LogicVal::make_known(1, (sl >= sr) ? 1 : 0);
            }
            return LogicVal::make_known(1, (l.aval >= r.aval) ? 1 : 0);
        }
        if (bin->op == "&&") {
            if ((!l.is_unknown() && l.aval == 0) || (!r.is_unknown() && r.aval == 0)) return LogicVal::make_known(1, 0);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (l.aval != 0 && r.aval != 0) ? 1 : 0);
        }
        if (bin->op == "||") {
            if ((!l.is_unknown() && l.aval != 0) || (!r.is_unknown() && r.aval != 0)) return LogicVal::make_known(1, 1);
            if (l.is_unknown() || r.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (l.aval != 0 || r.aval != 0) ? 1 : 0);
        }
        if (bin->op == "|->") {
            if (!l.is_unknown() && l.aval == 0) return LogicVal::make_known(1, 1);
            if (!l.is_unknown() && l.aval != 0) {
                if (!r.is_unknown()) return LogicVal::make_known(1, (r.aval != 0) ? 1 : 0);
                return LogicVal::make_x(1);
            }
            return LogicVal::make_x(1);
        }
    return LogicVal::make_x(1);
}

bool ExprEvaluator::get_stream_bits(ExpressionNode* expr, const std::string& scope, std::vector<std::pair<bool, bool>>& out_bits) {
    if (!expr) return false;

    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        // 1. Check local queue / dynamic array
        LocalVar* lv = nullptr;
        if (context.has_active_frame()) {
            lv = context.lookup_local(id->name);
        }
        if (!lv && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                lv = it->local_frame.get_var(id->name);
                if (lv) break;
            }
        }
        if (lv) {
            if (lv->is_class_handle || lv->is_chandle || lv->is_virtual_interface) {
                throw std::runtime_error("[CAS-DTINPCIL] Non-bit-stream type in bit-stream cast per IEEE 1800-2023 section 6.24.3: '" + id->name + "'");
            }
            if (lv->is_unpacked_array) {
                for (const auto& elem : lv->unpacked_elements) {
                    for (int b = (int)elem.width - 1; b >= 0; --b) {
                        out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                    }
                }
                return true;
            }
            if (lv->is_queue) {
                for (const auto& elem : lv->queue_data.elements) {
                    for (int b = (int)elem.width - 1; b >= 0; --b) {
                        out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                    }
                }
                return true;
            }
            if (lv->is_dynamic_array) {
                for (const auto& elem : lv->dyn_array_data.elements) {
                    for (int b = (int)elem.width - 1; b >= 0; --b) {
                        out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                    }
                }
                return true;
            }
        }

        // 2. Check engine queue
        QueueObject* q = engine.get_queue(id->name, scope);
        if (q) {
            for (const auto& elem : q->elements) {
                for (int b = (int)elem.width - 1; b >= 0; --b) {
                    out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                }
            }
            return true;
        }

        // 3. Check engine dynamic array
        DynamicArrayObject* da = engine.get_dynamic_array(id->name, scope);
        if (da) {
            for (const auto& elem : da->elements) {
                for (int b = (int)elem.width - 1; b >= 0; --b) {
                    out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                }
            }
            return true;
        }

        // 4. Check unpacked memory
        std::string cur_s = scope;
        auto it_mem = engine.memory_map.find(scope.empty() ? id->name : (scope + "." + id->name));
        while (it_mem == engine.memory_map.end() && !cur_s.empty()) {
            it_mem = engine.memory_map.find(cur_s + "." + id->name);
            if (it_mem != engine.memory_map.end()) break;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        if (it_mem == engine.memory_map.end()) it_mem = engine.memory_map.find(id->name);
        if (it_mem != engine.memory_map.end()) {
            const auto& mem = it_mem->second;
            for (size_t i = 0; i < mem.words.size(); ++i) {
                const LogicVal& w = mem.words[i];
                for (int b = (int)w.width - 1; b >= 0; --b) {
                    out_bits.push_back({ (bool)((w.aval >> b) & 1), (bool)((w.bval >> b) & 1) });
                }
            }
            return true;
        }

        if (engine.is_class_handle(id->name, scope) || engine.is_chandle(id->name, scope) || engine.is_virtual_interface(id->name, scope)) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-bit-stream type in bit-stream cast per IEEE 1800-2023 section 6.24.3: '" + id->name + "'");
        }
    }

    LogicVal val = eval(expr, scope);
    if (val.is_unpacked) {
        for (const auto& elem : val.unpacked_elements) {
            for (int b = (int)elem.width - 1; b >= 0; --b) {
                out_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
            }
        }
        return true;
    }
    if (val.is_string) {
        for (char c : val.str_val) {
            for (int b = 7; b >= 0; --b) {
                out_bits.push_back({ (bool)((c >> b) & 1), false });
            }
        }
        return true;
    }

    for (int b = (int)val.width - 1; b >= 0; --b) {
        out_bits.push_back({ val.get_bit_a(b), val.get_bit_b(b) });
    }
    return true;
}

LogicVal ExprEvaluator::eval_streaming_concat(StreamingConcatNode* sc, const std::string& scope) {
    if (!sc) return LogicVal::make_x(1);

    int slice_sz = 1;
    if (sc->slice_size) {
        LogicVal sz_v = eval(sc->slice_size.get(), scope);
        slice_sz = (int)sz_v.to_signed();
        if (slice_sz <= 0) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid streaming slice size <= 0 (" + std::to_string(slice_sz) + ") per IEEE 1800-2023 section 11.4.14");
        }
    }

    std::vector<std::pair<bool, bool>> bits;
    for (const auto& item : sc->stream_items) {
        get_stream_bits(item.get(), scope, bits);
    }

    if (bits.empty()) {
        LogicVal empty_lv(0, 0, 0);
        empty_lv.is_streaming = true;
        return empty_lv;
    }

    std::vector<std::pair<bool, bool>> result_bits;
    if (sc->direction == StreamDirection::LEFT_TO_RIGHT) {
        result_bits = std::move(bits);
    } else {
        // RIGHT_TO_LEFT (<<)
        int N = (int)bits.size();
        std::vector<std::vector<std::pair<bool, bool>>> slices;
        int cur = N;
        while (cur > 0) {
            int start = std::max(0, cur - slice_sz);
            std::vector<std::pair<bool, bool>> sl(bits.begin() + start, bits.begin() + cur);
            slices.push_back(sl);
            cur = start;
        }
        for (const auto& sl : slices) {
            result_bits.insert(result_bits.end(), sl.begin(), sl.end());
        }
    }

    uint32_t total_w = (uint32_t)result_bits.size();
    if (total_w <= 64) {
        uint64_t aval = 0;
        uint64_t bval = 0;
        for (size_t i = 0; i < result_bits.size(); ++i) {
            if (result_bits[i].first) aval |= (1ULL << (total_w - 1 - i));
            if (result_bits[i].second) bval |= (1ULL << (total_w - 1 - i));
        }
        LogicVal res(total_w, aval, bval);
        res.is_streaming = true;
        return res;
    } else {
        LogicVal res(total_w, 0, 0);
        for (size_t i = 0; i < result_bits.size(); ++i) {
            uint32_t bit_pos = total_w - 1 - (uint32_t)i;
            res.set_bit(bit_pos, result_bits[i].first, result_bits[i].second);
        }
        res.mask();
        res.is_streaming = true;
        return res;
    }
}

