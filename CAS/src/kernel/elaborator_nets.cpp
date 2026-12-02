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

