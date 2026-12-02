#include "elaborator_internal.hpp"

size_t Elaborator::get_or_create_net(const std::string& scoped_name, uint32_t width, bool is_signed, NetKind kind) {
    if (result.net_map.find(scoped_name) != result.net_map.end()) {
        size_t existing_id = result.net_map[scoped_name];
        if (result.netlist[existing_id].kind == NetKind::WIRE && kind != NetKind::WIRE) {
            result.netlist[existing_id].kind = kind;
            if (kind == NetKind::VAR) {
                result.netlist[existing_id].value = LogicVal::make_x(width);
                result.netlist[existing_id].prev_value = LogicVal::make_x(width);
            }
        }
        return existing_id;
    }
    size_t id = result.netlist.size();
    result.netlist.emplace_back(scoped_name, width, is_signed, kind);
    result.netlist.back().vcd_id = VcdDumper::generate_vcd_id(id);
    result.net_map[scoped_name] = id;
    return id;
}
std::string Elaborator::resolve_scoped_name(const std::string& scope, const std::string& name) const {
    size_t dot_pos = name.find('.');
    while (dot_pos != std::string::npos) {
        std::string prefix = name.substr(0, dot_pos);
        std::string suffix = name.substr(dot_pos + 1);
        std::string scoped_prefix = scope.empty() ? prefix : (scope + "." + prefix);

        auto it = result.interface_port_map.find(scoped_prefix);
        if (it != result.interface_port_map.end()) {
            std::string bound = it->second;
            while (result.interface_port_map.find(bound) != result.interface_port_map.end()) {
                bound = result.interface_port_map.at(bound);
            }
            return bound + "." + suffix;
        }
        auto it2 = result.interface_port_map.find(prefix);
        if (it2 != result.interface_port_map.end()) {
            std::string bound = it2->second;
            while (result.interface_port_map.find(bound) != result.interface_port_map.end()) {
                bound = result.interface_port_map.at(bound);
            }
            return bound + "." + suffix;
        }
        dot_pos = name.find('.', dot_pos + 1);
    }
    return scope.empty() ? name : (scope + "." + name);
}

size_t Elaborator::get_net_id(const std::string& scope, const std::string& name) const {
    std::string cur_scope = scope;
    while (true) {
        std::string resolved = resolve_scoped_name(cur_scope, name);
        auto it = result.net_map.find(resolved);
        if (it != result.net_map.end()) return it->second;

        std::string scoped = cur_scope.empty() ? name : (cur_scope + "." + name);
        auto it3 = result.net_map.find(scoped);
        if (it3 != result.net_map.end()) return it3->second;

        if (!cur_scope.empty()) {
            std::string colon_scoped = cur_scope + "::" + name;
            auto itc = result.net_map.find(colon_scoped);
            if (itc != result.net_map.end()) return itc->second;
        }

        if (cur_scope.empty()) break;
        auto dot = cur_scope.rfind('.');
        if (dot == std::string::npos) cur_scope = "";
        else cur_scope = cur_scope.substr(0, dot);
    }

    auto it2 = result.net_map.find(name);
    if (it2 != result.net_map.end()) return it2->second;

    auto it_unit = result.net_map.find("$unit." + name);
    if (it_unit != result.net_map.end()) return it_unit->second;

    return (size_t)-1;
}

size_t Elaborator::resolve_target_net_id(const std::string& target, const std::string& scope) const {
    std::string resolved_target = target;
    auto dot_pos_if = target.find('.');
    if (dot_pos_if != std::string::npos) {
        std::string prefix = target.substr(0, dot_pos_if);
        std::string suffix = target.substr(dot_pos_if + 1);
        std::string scoped_prefix = scope.empty() ? prefix : (scope + "." + prefix);
        if (result.interface_port_map.find(scoped_prefix) != result.interface_port_map.end()) {
            resolved_target = result.interface_port_map.at(scoped_prefix) + "." + suffix;
        } else if (result.interface_port_map.find(prefix) != result.interface_port_map.end()) {
            resolved_target = result.interface_port_map.at(prefix) + "." + suffix;
        }
        std::string scoped_cb = scope.empty() ? prefix : (scope + "." + prefix);
        if (result.clocking_block_map.find(scoped_cb) != result.clocking_block_map.end()) {
            size_t cb_idx = result.clocking_block_map.at(scoped_cb);
            const auto& cb = result.clocking_blocks[cb_idx];
            auto it_sig = cb.signals.find(suffix);
            if (it_sig != cb.signals.end()) {
                return it_sig->second.net_id;
            }
        } else if (result.clocking_block_map.find(prefix) != result.clocking_block_map.end()) {
            size_t cb_idx = result.clocking_block_map.at(prefix);
            const auto& cb = result.clocking_blocks[cb_idx];
            auto it_sig = cb.signals.find(suffix);
            if (it_sig != cb.signals.end()) {
                return it_sig->second.net_id;
            }
        }
    }
    // Check if target is a memory array in current scope or ancestors
    std::string cur_s = scope;
    while (!cur_s.empty()) {
        std::string cand = cur_s + "." + resolved_target;
        if (result.memory_map.find(cand) != result.memory_map.end() ||
            result.assoc_array_map.find(cand) != result.assoc_array_map.end() ||
            result.dynamic_array_map.find(cand) != result.dynamic_array_map.end() ||
            result.queue_map.find(cand) != result.queue_map.end()) {
            return (size_t)-1;
        }
        auto dot = cur_s.rfind('.');
        if (dot == std::string::npos) cur_s = "";
        else cur_s = cur_s.substr(0, dot);
    }
    if (result.memory_map.find(resolved_target) != result.memory_map.end() ||
        result.assoc_array_map.find(resolved_target) != result.assoc_array_map.end() ||
        result.dynamic_array_map.find(resolved_target) != result.dynamic_array_map.end() ||
        result.queue_map.find(resolved_target) != result.queue_map.end()) {
        return (size_t)-1;
    }

    std::string scoped = scope.empty() ? resolved_target : (scope + "." + resolved_target);
    if (result.net_map.find(scoped) != result.net_map.end()) {
        return result.net_map.at(scoped);
    }
    cur_s = scope;
    while (!cur_s.empty()) {
        std::string candidate = cur_s + "." + resolved_target;
        if (result.net_map.find(candidate) != result.net_map.end()) {
            return result.net_map.at(candidate);
        }
        auto dot = cur_s.rfind('.');
        if (dot == std::string::npos) cur_s = "";
        else cur_s = cur_s.substr(0, dot);
    }
    if (result.net_map.find(resolved_target) != result.net_map.end()) {
        return result.net_map.at(resolved_target);
    }
    auto dot_pos = target.rfind('.');
    if (dot_pos != std::string::npos) {
        std::string base_target = target.substr(0, dot_pos);
        std::string scoped_base = scope.empty() ? base_target : (scope + "." + base_target);
        if (result.memory_map.find(scoped_base) != result.memory_map.end() ||
            result.memory_map.find(base_target) != result.memory_map.end() ||
            result.assoc_array_map.find(scoped_base) != result.assoc_array_map.end() ||
            result.assoc_array_map.find(base_target) != result.assoc_array_map.end()) {
            return (size_t)-1;
        }
        if (result.net_map.find(scoped_base) != result.net_map.end()) {
            return result.net_map.at(scoped_base);
        }
        if (result.net_map.find(base_target) != result.net_map.end()) {
            return result.net_map.at(base_target);
        }
        for (const auto& kv : result.net_map) {
            if (kv.first.size() > target.size() &&
                kv.first.rfind("." + target) == kv.first.size() - (target.size() + 1)) {
                return kv.second;
            }
        }
    }
    return (size_t)-1;
}

NetSliceRef Elaborator::resolve_slice_ref(ExpressionNode* expr, const std::string& scope) {
    if (!expr) {
        throw std::runtime_error("Cannot resolve null expression in resolve_slice_ref");
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        if (ma->index_expr) {
            IndexSelectNode idx_node(ma->var_name + "." + ma->member_name, ma->index_expr->clone());
            return resolve_slice_ref(&idx_node, scope);
        }
        IdentifierNode id_node(ma->var_name + "." + ma->member_name);
        return resolve_slice_ref(&id_node, scope);
    }
    if (auto ident = dynamic_cast<IdentifierNode*>(expr)) {
        size_t id = get_net_id(scope, ident->name);
        if (id != (size_t)-1) {
            return {id, 0, result.netlist[id].width};
        }
        std::string iname = ident->name;
        size_t dot_pos = iname.rfind('.');
        std::string memb = "";
        while (dot_pos != std::string::npos) {
            std::string base = iname.substr(0, dot_pos);
            memb = iname.substr(dot_pos + 1);
            size_t bid = get_net_id(scope, base);
            if (bid != (size_t)-1) {
                if (!memb.empty()) {
                    uint32_t off = 0;
                    uint32_t len = result.netlist[bid].width;
                    if (resolve_struct_member_slice(bid, memb, scope, off, len)) {
                        return {bid, off, len};
                    }
                }
                return {bid, 0, result.netlist[bid].width};
            }
            dot_pos = iname.rfind('.', dot_pos - 1);
        }
        if (ident->name.find('.') == std::string::npos && ident->name.find("::") == std::string::npos) {
            std::string full_name = scope.empty() ? ident->name : (scope + "." + ident->name);
            if (result.param_map.count(full_name) || result.param_map.count(ident->name) ||
                result.param_val_map.count(full_name) || result.param_val_map.count(ident->name) ||
                result.enum_constant_map.count(full_name) || result.enum_constant_map.count(ident->name)) {
                throw std::runtime_error("Identifier '" + ident->name + "' is a parameter/enum, not a net reference");
            }
            NetKind nk = NetKind::WIRE;
            if (current_module) {
                if (current_module->default_nettype == "tri1") nk = NetKind::TRI1;
                else if (current_module->default_nettype == "tri0") nk = NetKind::TRI0;
                else if (current_module->default_nettype == "wand") nk = NetKind::WAND;
                else if (current_module->default_nettype == "wor") nk = NetKind::WOR;
            }
            size_t new_id = get_or_create_net(full_name, 1, false, nk);
            return {new_id, 0, 1};
        }
        throw std::runtime_error("Cannot resolve net reference for '" + ident->name + "' in scope '" + scope + "'");
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        size_t id = get_net_id(scope, idx->name);
        std::string full_name = (id != (size_t)-1) ? result.netlist[id].name : (scope.empty() ? idx->name : (scope + "." + idx->name));
        uint32_t struct_member_offset = 0;
        uint32_t struct_member_len = 0;
        uint32_t struct_member_ew = 0;
        int64_t struct_member_olow = 0;
        int64_t base_low = 0;
        if (id == (size_t)-1) {
            std::string iname = idx->name;
            size_t dot_pos = iname.rfind('.');
            std::string memb = "";
            while (dot_pos != std::string::npos) {
                std::string base = iname.substr(0, dot_pos);
                memb = iname.substr(dot_pos + 1);
                size_t bid = get_net_id(scope, base);
                if (bid != (size_t)-1) {
                    id = bid;
                    full_name = result.netlist[bid].name;
                    break;
                }
                dot_pos = iname.rfind('.', dot_pos - 1);
            }
            if (id != (size_t)-1 && !memb.empty()) {
                uint32_t off = 0;
                uint32_t len = result.netlist[id].width;
                int64_t memb_lsb = 0;
                uint32_t memb_ew = 1;
                int64_t memb_olow = 0;
                if (resolve_struct_member_slice(id, memb, scope, off, len, memb_lsb, &memb_ew, &memb_olow)) {
                    struct_member_offset = off;
                    struct_member_len = len;
                    struct_member_ew = memb_ew;
                    struct_member_olow = memb_olow;
                    base_low = (memb_ew > 1) ? memb_olow : memb_lsb;
                }
            }
            if (id == (size_t)-1) {
                throw std::runtime_error("Cannot resolve net slice reference for '" + idx->name + "' in scope '" + scope + "'");
            }
        }

        auto it_vdm = result.var_dimensions.find(full_name);
        if (it_vdm == result.var_dimensions.end()) {
            it_vdm = result.var_dimensions.find(idx->name);
        }
        if (it_vdm == result.var_dimensions.end()) {
            std::string cur_s = scope;
            while (!cur_s.empty()) {
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
                std::string cand = cur_s.empty() ? idx->name : (cur_s + "." + idx->name);
                it_vdm = result.var_dimensions.find(cand);
                if (it_vdm != result.var_dimensions.end()) break;
            }
        }

        if (it_vdm == result.var_dimensions.end() && id != (size_t)-1 && !result.netlist[id].type_name.empty()) {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(result.netlist[id].type_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                VariableDimMetadata vdm = *tmeta;
                vdm.name = full_name;
                result.var_dimensions[full_name] = vdm;
                it_vdm = result.var_dimensions.find(full_name);
            }
        }

        if (struct_member_ew <= 1 && it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
            size_t M = it_vdm->second.dimensions.size();
            uint32_t total_dim_size = 1;
            for (const auto& d : it_vdm->second.dimensions) {
                total_dim_size *= (uint32_t)d.size();
            }
            uint32_t elem_w = 1;
            if (total_dim_size > 0 && result.netlist[id].width > total_dim_size && (result.netlist[id].width % total_dim_size == 0)) {
                elem_w = result.netlist[id].width / total_dim_size;
            }
            std::vector<uint32_t> strides(M, elem_w);
            for (int k = (int)M - 2; k >= 0; --k) {
                strides[k] = strides[k + 1] * (uint32_t)it_vdm->second.dimensions[k + 1].size();
            }

            struct DimIndex {
                ExpressionNode* msb = nullptr;
                ExpressionNode* lsb = nullptr;
                bool is_part_select = false;
                bool is_plus_colon = false;
                bool is_minus_colon = false;
            };
            std::vector<DimIndex> dims;
            if (idx->msb_expr) {
                dims.push_back({idx->msb_expr.get(), idx->lsb_expr ? idx->lsb_expr.get() : nullptr, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon});
            }
            if (idx->has_bit_select && idx->bit_msb_expr) {
                bool is_part = (idx->bit_lsb_expr != nullptr) || idx->is_plus_colon || idx->is_minus_colon;
                dims.push_back({idx->bit_msb_expr.get(), idx->bit_lsb_expr ? idx->bit_lsb_expr.get() : nullptr, is_part, idx->is_plus_colon, idx->is_minus_colon});
            }
            for (const auto& ei : idx->extra_indices) {
                if (ei) {
                    if (auto part = dynamic_cast<IndexSelectNode*>(ei.get())) {
                        bool is_part = part->is_part_select || (part->lsb_expr != nullptr) || part->is_plus_colon || part->is_minus_colon;
                        dims.push_back({part->msb_expr.get(), part->lsb_expr ? part->lsb_expr.get() : nullptr, is_part, part->is_plus_colon, part->is_minus_colon});
                    } else {
                        dims.push_back({ei.get(), nullptr, false, false, false});
                    }
                }
            }

            size_t N = dims.size();
            if (N > 0 && N <= M) {
                uint32_t total_off = struct_member_offset;
                uint32_t slice_w = 0;
                for (size_t d = 0; d < N; ++d) {
                    const auto& dim_info = it_vdm->second.dimensions[d];
                    bool is_ascending = (dim_info.left <= dim_info.right);
                    int64_t dim_low = dim_info.low();
                    if (d == 0 && base_low > 0 && dim_low == 0) dim_low = base_low;
                    const auto& di = dims[d];
                    if (di.is_part_select) {
                        uint64_t b_msb = eval_const_expr(di.msb, scope);
                        uint64_t b_lsb = 0;
                        uint32_t count = 1;
                        if (di.is_plus_colon) {
                            count = di.lsb ? (uint32_t)eval_const_expr(di.lsb, scope) : 1;
                            b_lsb = b_msb;
                        } else if (di.is_minus_colon) {
                            count = di.lsb ? (uint32_t)eval_const_expr(di.lsb, scope) : 1;
                            b_lsb = (b_msb >= count - 1) ? (b_msb - count + 1) : 0;
                        } else {
                            b_lsb = di.lsb ? eval_const_expr(di.lsb, scope) : b_msb;
                            count = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                        }
                        if (is_ascending) {
                            uint64_t max_b = std::max(b_msb, b_lsb);
                            int64_t eff_off = dim_info.right - (int64_t)max_b;
                            if (eff_off < 0) eff_off = 0;
                            total_off += (uint32_t)eff_off * strides[d];
                        } else {
                            uint64_t min_b = std::min(b_msb, b_lsb);
                            if (dim_low > 0 && min_b >= (uint64_t)dim_low) min_b -= (uint64_t)dim_low;
                            total_off += (uint32_t)min_b * strides[d];
                        }
                        slice_w = count * strides[d];
                    } else {
                        uint64_t val = eval_const_expr(di.msb, scope);
                        if (is_ascending) {
                            int64_t eff_off = dim_info.right - (int64_t)val;
                            if (eff_off < 0) eff_off = 0;
                            total_off += (uint32_t)eff_off * strides[d];
                        } else {
                            if (dim_low > 0 && val >= (uint64_t)dim_low) val -= (uint64_t)dim_low;
                            total_off += (uint32_t)val * strides[d];
                        }
                        if (d == N - 1) {
                            slice_w = (struct_member_len > 0) ? struct_member_len : strides[d];
                        }
                    }
                }
                return {id, total_off, slice_w};
            }
        }

        uint32_t d1_width = 1;
        int64_t d1_low = 0;
        if (it_vdm == result.var_dimensions.end() && id != (size_t)-1 && !result.netlist[id].type_name.empty()) {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(result.netlist[id].type_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                VariableDimMetadata vdm = *tmeta;
                vdm.name = full_name;
                result.var_dimensions[full_name] = vdm;
                it_vdm = result.var_dimensions.find(full_name);
            }
        }

        if (struct_member_ew <= 1 && it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
            if (base_low == 0) base_low = it_vdm->second.dimensions[0].low();
            if (it_vdm->second.dimensions.size() > 1) {
                d1_width = (uint32_t)it_vdm->second.dimensions[1].size();
                d1_low = it_vdm->second.dimensions[1].low();
            } else if (it_vdm->second.dimensions[0].size() > 0 && result.netlist[id].width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                d1_width = result.netlist[id].width / (uint32_t)it_vdm->second.dimensions[0].size();
            }
        }
        if (struct_member_ew > 1) {
            d1_width = struct_member_ew;
            base_low = struct_member_olow;
        }

        if (idx->has_bit_select && idx->bit_msb_expr) {
            uint64_t d0_idx = eval_const_expr(idx->msb_expr.get(), scope);
            if (base_low > 0 && d0_idx >= (uint64_t)base_low) d0_idx -= (uint64_t)base_low;
            if (idx->is_plus_colon) {
                uint64_t b_base = eval_const_expr(idx->bit_msb_expr.get(), scope);
                uint64_t b_width = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : 1;
                if (d1_low > 0 && b_base >= (uint64_t)d1_low) b_base -= (uint64_t)d1_low;
                uint64_t total_off = struct_member_offset + d0_idx * d1_width + b_base;
                return {id, (uint32_t)total_off, (uint32_t)b_width};
            } else if (idx->is_minus_colon) {
                uint64_t b_base = eval_const_expr(idx->bit_msb_expr.get(), scope);
                uint64_t b_width = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : 1;
                uint64_t lsb = (b_base >= b_width - 1) ? (b_base - b_width + 1) : 0;
                if (d1_low > 0 && lsb >= (uint64_t)d1_low) lsb -= (uint64_t)d1_low;
                uint64_t total_off = struct_member_offset + d0_idx * d1_width + lsb;
                return {id, (uint32_t)total_off, (uint32_t)b_width};
            } else if (idx->bit_lsb_expr) {
                uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), scope);
                uint64_t b_lsb = eval_const_expr(idx->bit_lsb_expr.get(), scope);
                uint32_t w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                uint64_t lsb = std::min(b_msb, b_lsb);
                if (d1_low > 0 && lsb >= (uint64_t)d1_low) lsb -= (uint64_t)d1_low;
                uint64_t total_off = struct_member_offset + d0_idx * d1_width + lsb;
                return {id, (uint32_t)total_off, w};
            } else {
                uint64_t b_idx = eval_const_expr(idx->bit_msb_expr.get(), scope);
                if (d1_low > 0 && b_idx >= (uint64_t)d1_low) b_idx -= (uint64_t)d1_low;
                uint64_t total_off = struct_member_offset + d0_idx * d1_width + b_idx;
                return {id, (uint32_t)total_off, 1};
            }
        }

        if (idx->is_plus_colon) {
            uint64_t base = eval_const_expr(idx->msb_expr.get(), scope);
            uint64_t width = idx->lsb_expr ? eval_const_expr(idx->lsb_expr.get(), scope) : 1;
            if (base_low > 0 && base >= (uint64_t)base_low) base -= (uint64_t)base_low;
            return {id, (uint32_t)(struct_member_offset + base), (uint32_t)width};
        } else if (idx->is_minus_colon) {
            uint64_t base = eval_const_expr(idx->msb_expr.get(), scope);
            uint64_t width = idx->lsb_expr ? eval_const_expr(idx->lsb_expr.get(), scope) : 1;
            uint64_t lsb = (base >= width - 1) ? (base - width + 1) : 0;
            if (base_low > 0 && lsb >= (uint64_t)base_low) lsb -= (uint64_t)base_low;
            return {id, (uint32_t)(struct_member_offset + lsb), (uint32_t)width};
        } else if (idx->is_part_select) {
            uint64_t msb = eval_const_expr(idx->msb_expr.get(), scope);
            uint64_t lsb = eval_const_expr(idx->lsb_expr.get(), scope);
            uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
            uint64_t eff_lsb = std::min(msb, lsb);
            if (base_low > 0 && eff_lsb >= (uint64_t)base_low) eff_lsb -= (uint64_t)base_low;
            return {id, (uint32_t)(struct_member_offset + eff_lsb), w};
        } else {
            uint64_t off = eval_const_expr(idx->msb_expr.get(), scope);
            if (base_low > 0 && off >= (uint64_t)base_low) off -= (uint64_t)base_low;
            uint32_t out_w = (struct_member_ew > 1) ? struct_member_ew : d1_width;
            return {id, (uint32_t)(struct_member_offset + off * d1_width), out_w};
        }
    }
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_unbased) {
            throw std::runtime_error("Unbased unsized literal requires target width expansion");
        }
        static size_t const_counter = 0;
        std::string const_net_name = scope + ".__const_port_" + std::to_string(const_counter++);
        size_t id = get_or_create_net(const_net_name, num->width, false);
        LogicVal val(num->width, num->aval, num->bval);
        if (num->width > 64 && !num->wide_aval.empty()) {
            val.wide_aval = num->wide_aval;
            val.wide_bval = num->wide_bval;
            val.mask();
        }
        result.netlist[id].set(val);
        return {id, 0, num->width};
    }

    throw std::runtime_error("Cannot resolve net slice reference for non-slice expression");
}


void Elaborator::elaborate_module_ports_and_nets(ModuleNode* mod, const std::string& scope,
                                                 const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                                 const std::string& parent_scope,
                                                 std::ostream* debug_out) {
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
}
