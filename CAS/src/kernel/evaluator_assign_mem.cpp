#include "evaluator_internal.hpp"

bool Evaluator::exec_mem_proc_assign_stmt(StatementNode* stmt, BoundProcess& bp) {
    if (auto mem_assign = dynamic_cast<MemAssignNode*>(stmt)) {
        QueueObject* q = engine.get_queue(mem_assign->mem_name, bp.scope);
        if (q) {
            expr_eval.queue_dollar_stack.push_back((int64_t)q->size() - 1);
            LogicVal addr_val = eval_expr(mem_assign->addr_expr.get(), bp.scope);
            expr_eval.queue_dollar_stack.pop_back();
            LogicVal rhs_val = eval_expr(mem_assign->rhs.get(), bp.scope);
            if (!addr_val.is_unknown()) {
                int64_t idx = addr_val.is_signed ? addr_val.to_signed() : (int64_t)addr_val.aval;
                q->set_elem(idx, rhs_val);
            }
            return true;
        }
        AssociativeArrayObject* assoc = nullptr;
        if (expr_eval.get_context().has_active_frame()) {
            LocalVar* local = expr_eval.get_context().lookup_local(mem_assign->mem_name);
            if (local && local->is_associative_array) assoc = &local->assoc_array_data;
        }
        if (!assoc && !bp.call_stack.empty()) {
            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(mem_assign->mem_name);
                if (local && local->is_associative_array) {
                    assoc = &local->assoc_array_data;
                    break;
                }
            }
        }
        if (!assoc) {
            assoc = engine.get_assoc_array(mem_assign->mem_name, bp.scope);
        }
        if (assoc) {
            LogicVal addr_val = eval_expr(mem_assign->addr_expr.get(), bp.scope);
            LogicVal rhs_val = eval_expr(mem_assign->rhs.get(), bp.scope);
            if (!addr_val.is_unknown()) {
                if (assoc->is_string_key) {
                    assoc->set(addr_val.to_ascii_string(), rhs_val);
                } else {
                    uint64_t key = addr_val.aval;
                    if (assoc->key_width < 64 && assoc->key_width > 0) {
                        key &= ((1ULL << assoc->key_width) - 1);
                    }
                    assoc->set(key, rhs_val);
                }
            }
            return true;
        }
        std::string scoped_mem = bp.scope.empty() ? mem_assign->mem_name : (bp.scope + "." + mem_assign->mem_name);
        if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
            engine.net_map.find(scoped_mem) == engine.net_map.end()) {
            std::string cur_s = bp.scope;
            while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + mem_assign->mem_name) == engine.memory_map.end()) {
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
            if (!cur_s.empty()) scoped_mem = cur_s + "." + mem_assign->mem_name;
            else if (engine.memory_map.find(mem_assign->mem_name) != engine.memory_map.end()) {
                scoped_mem = mem_assign->mem_name;
            }
        }
        LogicVal addr_val = eval_expr(mem_assign->addr_expr.get(), bp.scope);
        const PackedStructType* target_st = nullptr;
        std::string mem_tname = "";
        size_t net_id_chk = engine.get_net_id(bp.scope, mem_assign->mem_name);
        if (net_id_chk != (size_t)-1) {
            mem_tname = engine.netlist[net_id_chk].type_name;
            std::string fn = engine.netlist[net_id_chk].name;
            if (mem_tname.empty()) {
                if (engine.var_to_struct_type.count(fn)) mem_tname = engine.var_to_struct_type.at(fn);
                else if (engine.var_to_struct_type.count(mem_assign->mem_name)) mem_tname = engine.var_to_struct_type.at(mem_assign->mem_name);
            }
        }
        if (mem_tname.empty()) {
            std::string scoped_m = bp.scope.empty() ? mem_assign->mem_name : (bp.scope + "." + mem_assign->mem_name);
            if (engine.var_to_struct_type.count(scoped_m)) mem_tname = engine.var_to_struct_type.at(scoped_m);
            else if (engine.var_to_struct_type.count(mem_assign->mem_name)) mem_tname = engine.var_to_struct_type.at(mem_assign->mem_name);
        }
        if (!mem_assign->member_name.empty() && !mem_tname.empty()) {
            const PackedStructType* parent_st = expr_eval.find_struct_type(mem_tname, bp.scope);
            if (parent_st) {
                const StructMember* sm = parent_st->get_member(mem_assign->member_name);
                if (sm && !sm->type_name.empty()) mem_tname = sm->type_name;
            }
        }
        if (!mem_tname.empty()) {
            target_st = expr_eval.find_struct_type(mem_tname, bp.scope);
        }

        LogicVal rhs_val;
        if (target_st && dynamic_cast<UnpackedConcatNode*>(mem_assign->rhs.get())) {
            rhs_val = expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(mem_assign->rhs.get()), *target_st, bp.scope);
        } else {
            rhs_val = eval_expr(mem_assign->rhs.get(), bp.scope);
        }

        if (!addr_val.is_unknown()) {
            int64_t addr = (int64_t)addr_val.aval;
            if (!mem_assign->member_name.empty()) {
                std::string inst_net = mem_assign->mem_name + "[" + std::to_string(addr) + "]." + mem_assign->member_name;
                size_t inst_nid = engine.get_net_id(bp.scope, inst_net);
                if (inst_nid != (size_t)-1) {
                    auto& target_net = engine.netlist[inst_nid];
                    LogicVal casted = (target_net.type_name == "string" || rhs_val.is_string || target_net.type_name == "real" || target_net.type_name == "shortreal")
                        ? rhs_val
                        : LogicOps::cast_width(rhs_val, target_net.width, target_net.is_signed && rhs_val.is_signed);
                    if (mem_assign->has_member_select) {
                        uint32_t m_offset = 0;
                        uint32_t m_width = 1;
                        if (mem_assign->is_part_select) {
                            if (mem_assign->is_indexed_part_select) {
                                uint64_t base = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                                uint64_t width = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                                m_offset = mem_assign->is_plus_colon ? (uint32_t)base : (uint32_t)(base - width + 1);
                                m_width = (uint32_t)width;
                            } else {
                                uint64_t msb = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                                uint64_t lsb = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                                m_offset = (uint32_t)std::min(msb, lsb);
                                m_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                            }
                        } else {
                            m_offset = (uint32_t)eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                            m_width = 1;
                        }
                        LogicVal casted_slice = LogicOps::cast_width(rhs_val, m_width, false);
                        LogicVal cur_val = target_net.value;
                        cur_val.deposit_slice(m_offset, m_width, casted_slice);
                        casted = cur_val;
                    }
                    if (mem_assign->is_non_blocking) {
                        if (mem_assign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(mem_assign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, inst_nid, casted);
                        } else {
                            engine.scheduler.queue_nba(inst_nid, casted);
                        }
                    } else {
                        target_net.set(casted);
                        engine.scheduler.notify_net_changed(inst_nid);
                    }
                    return true;
                }
            }
            if (engine.memory_map.find(scoped_mem) != engine.memory_map.end()) {
                auto& mem = engine.memory_map.at(scoped_mem);
                if (!mem_assign->member_name.empty()) {
                    std::string net_scope = scoped_mem;
                    auto dot = net_scope.rfind('.');
                    if (dot != std::string::npos) net_scope = net_scope.substr(0, dot);
                    else net_scope = bp.scope;
                    std::string type_name = "";
                    if (engine.var_to_struct_type.find(scoped_mem) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(scoped_mem);
                    } else if (engine.var_to_struct_type.find(mem_assign->mem_name) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(mem_assign->mem_name);
                    }
                    std::string first_part = mem_assign->member_name;
                    auto dp = first_part.find('.');
                    if (dp != std::string::npos) first_part = first_part.substr(0, dp);
                    const PackedStructType* st = nullptr;
                    if (!type_name.empty()) {
                        st = expr_eval.find_struct_type_by_member(type_name, first_part, mem.word_width, bp.scope);
                        if (!st) st = expr_eval.find_struct_type(type_name, bp.scope);
                    }
                    if (!st) {
                        for (const auto& pair : engine.struct_types) {
                            if (pair.second.get_member(first_part)) {
                                if (mem.word_width > 0 && pair.second.total_width == mem.word_width) {
                                    st = &pair.second;
                                    break;
                                }
                            }
                        }
                    }
                    if (st) {
                        const StructMember* sm = nullptr;
                        const PackedStructType* cur_st = st;
                        std::string remaining = mem_assign->member_name;
                        uint32_t accum_off = 0;
                        uint32_t cur_len = mem.word_width;
                        const StructMember* last_sm = nullptr;
                        while (!remaining.empty() && cur_st) {
                            std::string part = remaining;
                            std::string next_part = "";
                            auto d_pos = remaining.find('.');
                            if (d_pos != std::string::npos) {
                                part = remaining.substr(0, d_pos);
                                next_part = remaining.substr(d_pos + 1);
                            }
                            const StructMember* cur_sm = cur_st->get_member(part);
                            if (!cur_sm) break;
                            last_sm = cur_sm;
                            accum_off += cur_sm->offset;
                            cur_len = cur_sm->width;
                            if (next_part.empty()) {
                                sm = last_sm;
                                break;
                            }
                            cur_st = expr_eval.find_struct_type(cur_sm->type_name, bp.scope);
                            if (!cur_st) cur_st = expr_eval.find_struct_type(cur_sm->type_name, net_scope);
                            remaining = next_part;
                        }
                        if (sm) {
                            uint32_t m_offset = accum_off;
                            uint32_t m_width = cur_len;
                            if (mem_assign->has_member_select) {
                                if (mem_assign->is_part_select) {
                                    if (mem_assign->is_indexed_part_select) {
                                        uint64_t base = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                                        uint64_t width = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                                        m_offset += mem_assign->is_plus_colon ? (uint32_t)base : (uint32_t)(base - width + 1);
                                        m_width = (uint32_t)width;
                                    } else {
                                        uint64_t msb = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                                        uint64_t lsb = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                                        m_offset += (uint32_t)std::min(msb, lsb);
                                        m_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                    }
                                } else {
                                    uint64_t b_idx = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                                    m_offset += (uint32_t)b_idx;
                                    m_width = 1;
                                }
                            }
                            LogicVal casted = LogicOps::cast_width(rhs_val, m_width, false);
                            LogicVal cur_word = mem.get_word(addr);
                            cur_word.deposit_slice(m_offset, m_width, casted);
                            LogicVal new_word = cur_word;
                            if (mem_assign->is_non_blocking) {
                                if (mem_assign->intra_delay > 0) {
                                    uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(mem_assign->intra_delay, bp);
                                    engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem, addr, new_word);
                                } else {
                                    engine.scheduler.queue_nba_mem(scoped_mem, addr, new_word);
                                }
                            } else {
                                LogicVal cur_w = mem.get_word(addr);
                                if (cur_w != new_word) {
                                    mem.set_word(addr, new_word);
                                    engine.scheduler.notify_mem_changed(scoped_mem);
                                }
                            }
                            return true;
                        }
                    }
                }
                if (mem_assign->is_non_blocking) {
                    if (mem_assign->intra_delay > 0) {
                        uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(mem_assign->intra_delay, bp);
                        engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem, addr, rhs_val);
                    } else {
                        engine.scheduler.queue_nba_mem(scoped_mem, addr, rhs_val);
                    }
                } else {
                    LogicVal cur_w = mem.get_word(addr);
                    if (cur_w != rhs_val) {
                        mem.set_word(addr, rhs_val);
                        engine.scheduler.notify_mem_changed(scoped_mem);
                    }
                }
            } else {
                size_t net_id = engine.get_net_id(bp.scope, mem_assign->mem_name);
                uint32_t prefix_mem_offset = 0;
                uint32_t prefix_mem_elem_w = 0;
                std::string member_struct_type = "";
                if (net_id == (size_t)-1 && mem_assign->mem_name.find('.') != std::string::npos) {
                    size_t dpos = mem_assign->mem_name.find('.');
                    std::string base_net = mem_assign->mem_name.substr(0, dpos);
                    std::string prefix_mem = mem_assign->mem_name.substr(dpos + 1);
                    net_id = engine.get_net_id(bp.scope, base_net);
                    if (net_id != (size_t)-1) {
                        std::string tname = engine.netlist[net_id].type_name;
                        std::string fn = engine.netlist[net_id].name;
                        if (tname.empty()) {
                            if (engine.var_to_struct_type.count(fn)) tname = engine.var_to_struct_type.at(fn);
                            else if (engine.var_to_struct_type.count(base_net)) tname = engine.var_to_struct_type.at(base_net);
                        }
                        const PackedStructType* st = nullptr;
                        if (!tname.empty()) {
                            st = expr_eval.find_struct_type_by_member(tname, prefix_mem, 0, bp.scope);
                            if (!st) st = expr_eval.find_struct_type(tname, bp.scope);
                        }
                        if (!st) {
                            for (const auto& pair : engine.struct_types) {
                                if (pair.second.get_member(prefix_mem)) {
                                    st = &pair.second;
                                    break;
                                }
                            }
                        }
                        if (st) {
                            const StructMember* sm = st->get_member(prefix_mem);
                            if (sm) {
                                prefix_mem_offset = sm->offset;
                                member_struct_type = sm->type_name;
                                prefix_mem_elem_w = (sm->elem_width > 1) ? sm->elem_width : sm->width;
                                if (!sm->type_name.empty()) {
                                    const PackedStructType* ist = expr_eval.find_struct_type(sm->type_name, bp.scope);
                                    if (ist && ist->total_width > 0) {
                                        prefix_mem_elem_w = ist->total_width;
                                    }
                                }
                            }
                        }
                    }
                }
                if (net_id != (size_t)-1) {
                    std::string full_target_name = engine.netlist[net_id].name;
                    uint32_t d1_width = 1;
                    int64_t base_low = 0;
                    bool is_ascending_dim0 = false;
                    int64_t dim0_right = 0;
                    if (prefix_mem_elem_w > 0) {
                        d1_width = prefix_mem_elem_w;
                    } else {
                        auto it_vdm = engine.var_dimensions.find(full_target_name);
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(bp.scope.empty() ? mem_assign->mem_name : (bp.scope + "." + mem_assign->mem_name));
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(mem_assign->mem_name);
                        if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                            base_low = it_vdm->second.dimensions[0].low();
                            if (it_vdm->second.dimensions[0].left < it_vdm->second.dimensions[0].right) {
                                is_ascending_dim0 = true;
                                dim0_right = it_vdm->second.dimensions[0].right;
                            }
                            if (it_vdm->second.dimensions.size() > 1) {
                                d1_width = 1;
                                for (size_t di = 1; di < it_vdm->second.dimensions.size(); ++di) {
                                    d1_width *= (uint32_t)it_vdm->second.dimensions[di].size();
                                }
                                if (it_vdm->second.dimensions[0].size() > 0) {
                                    uint32_t by_total = (uint32_t)(engine.netlist[net_id].width / it_vdm->second.dimensions[0].size());
                                    if (by_total > d1_width && (engine.netlist[net_id].width % it_vdm->second.dimensions[0].size() == 0)) {
                                        d1_width = by_total;
                                    }
                                }
                            } else if (it_vdm->second.dimensions[0].size() > 0) {
                                d1_width = (uint32_t)(engine.netlist[net_id].width / it_vdm->second.dimensions[0].size());
                            }
                        }
                    }
                    if (target_st && target_st->total_width > 0 && (d1_width <= 1 || d1_width < target_st->total_width)) {
                        d1_width = target_st->total_width;
                    }
                    int64_t elem_idx = is_ascending_dim0 ? (dim0_right - addr) : addr;
                    if (!is_ascending_dim0 && base_low != 0 && elem_idx >= base_low) elem_idx -= base_low;
                    uint32_t offset = prefix_mem_offset + (uint32_t)(elem_idx * d1_width);
                    uint32_t slice_w = d1_width;
                    const StructMember* sm = nullptr;

                    if (!mem_assign->member_name.empty()) {
                        const PackedStructType* st = nullptr;
                        std::string tname = !member_struct_type.empty() ? member_struct_type : engine.netlist[net_id].type_name;
                        if (tname.empty()) {
                            if (engine.var_to_struct_type.count(full_target_name)) {
                                tname = engine.var_to_struct_type.at(full_target_name);
                            } else if (engine.var_to_struct_type.count(mem_assign->mem_name)) {
                                tname = engine.var_to_struct_type.at(mem_assign->mem_name);
                            } else {
                                std::string cur_s = bp.scope;
                                while (!cur_s.empty()) {
                                    std::string scoped_var = cur_s + "." + mem_assign->mem_name;
                                    if (engine.var_to_struct_type.count(scoped_var)) {
                                        tname = engine.var_to_struct_type.at(scoped_var);
                                        break;
                                    }
                                    auto dot = cur_s.rfind('.');
                                    if (dot == std::string::npos) break;
                                    cur_s = cur_s.substr(0, dot);
                                }
                            }
                        }
                        std::string first_part = mem_assign->member_name;
                        auto dp = first_part.find('.');
                        if (dp != std::string::npos) first_part = first_part.substr(0, dp);

                        std::string net_scope = bp.scope;
                        if (net_id != (size_t)-1) {
                            auto dot = engine.netlist[net_id].name.rfind('.');
                            if (dot != std::string::npos) net_scope = engine.netlist[net_id].name.substr(0, dot);
                        }

                        if (!tname.empty()) {
                            st = expr_eval.find_struct_type_by_member(tname, first_part, d1_width, bp.scope);
                            if (!st) st = expr_eval.find_struct_type_by_member(tname, first_part, d1_width, net_scope);
                            if (!st) st = expr_eval.find_struct_type(tname, bp.scope);
                            if (!st) st = expr_eval.find_struct_type(tname, net_scope);
                        }
                        if (!st) {
                            for (const auto& pair : engine.struct_types) {
                                if (pair.second.get_member(first_part)) {
                                    if (d1_width > 0 && pair.second.total_width == d1_width) {
                                        st = &pair.second;
                                        break;
                                    }
                                    if (engine.netlist[net_id].width > 0 && pair.second.total_width > 0 &&
                                        (engine.netlist[net_id].width % pair.second.total_width == 0)) {
                                        st = &pair.second;
                                        break;
                                    }
                                }
                            }
                        }
                    if (st) {
                        const PackedStructType* cur_st = st;
                        std::string remaining = mem_assign->member_name;
                        uint32_t accum_off = 0;
                        uint32_t cur_len = d1_width;
                        const StructMember* last_sm = nullptr;
                        while (!remaining.empty() && cur_st) {
                            std::string part = remaining;
                            std::string next_part = "";
                            auto d_pos = remaining.find('.');
                            if (d_pos != std::string::npos) {
                                part = remaining.substr(0, d_pos);
                                next_part = remaining.substr(d_pos + 1);
                            }
                            const StructMember* cur_sm = cur_st->get_member(part);
                            if (!cur_sm) break;
                            last_sm = cur_sm;
                            accum_off += cur_sm->offset;
                            cur_len = cur_sm->width;
                            if (next_part.empty()) {
                                sm = last_sm;
                                break;
                            }
                            cur_st = expr_eval.find_struct_type(cur_sm->type_name, bp.scope);
                            if (!cur_st) cur_st = expr_eval.find_struct_type(cur_sm->type_name, net_scope);
                            remaining = next_part;
                        }
                        if (sm) {
                            if (st->total_width > 0 && d1_width <= 1 && engine.netlist[net_id].width >= st->total_width) {
                                d1_width = st->total_width;
                                offset = prefix_mem_offset + (uint32_t)(elem_idx * d1_width);
                            }
                            offset += accum_off;
                            slice_w = cur_len;
                        }
                    }
                }

                if (mem_assign->has_member_select) {
                    uint32_t ew = (sm && sm->elem_width > 0) ? sm->elem_width : 1;
                    int64_t olow = sm ? sm->outer_low : 0;
                    if (mem_assign->is_part_select) {
                        uint32_t eff_lsb = 0;
                        uint32_t count = 0;
                        if (mem_assign->is_indexed_part_select) {
                            uint64_t base = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                            uint64_t width = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                            eff_lsb = mem_assign->is_plus_colon ? (uint32_t)base : (uint32_t)(base - width + 1);
                            count = (uint32_t)width;
                        } else {
                            uint64_t msb = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                            uint64_t lsb = eval_expr(mem_assign->member_lsb_expr.get(), bp.scope).aval;
                            eff_lsb = (uint32_t)std::min(msb, lsb);
                            count = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        }
                        if (eff_lsb >= (uint32_t)olow) eff_lsb -= (uint32_t)olow;
                        offset += eff_lsb * ew;
                        slice_w = count * ew;
                    } else {
                        uint64_t b_idx = eval_expr(mem_assign->member_msb_expr.get(), bp.scope).aval;
                        if (b_idx >= (uint64_t)olow) b_idx -= (uint64_t)olow;
                        offset += (uint32_t)b_idx * ew;
                        slice_w = ew;
                    }
                }

                    LogicVal casted_slice = LogicOps::cast_width(rhs_val, slice_w, false);
                    if (mem_assign->is_non_blocking) {
                        if (mem_assign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(mem_assign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, net_id, casted_slice, offset, slice_w, true);
                        } else {
                            engine.scheduler.queue_nba(net_id, casted_slice, offset, slice_w, true);
                        }
                    } else {
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        auto old_v = engine.netlist[target_id].value;
                        auto cur = old_v;
                        cur.deposit_slice(offset, slice_w, casted_slice);
                        engine.netlist[target_id].set(cur);
                        if (target_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[target_id]) {
                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(cur);
                                }
                            }
                        }
                        if (engine.netlist[target_id].value != old_v) {
                            engine.scheduler.notify_net_changed(target_id, &old_v);
                        }
                    }
                }
            }
        }
        return true;
    }

    // IEEE 1800-2023 §10.6.1: Blocking Assignment
    if (auto passign = dynamic_cast<ProceduralAssignNode*>(stmt)) {
        if (!passign->target.empty() && passign->target.front() == '{' && passign->target.back() == '}') {
            std::string inner = passign->target.substr(1, passign->target.size() - 2);
            std::vector<std::string> sub_targets;
            std::stringstream ss(inner);
            std::string item;
            while (std::getline(ss, item, ',')) {
                size_t start = item.find_first_not_of(" \t");
                size_t end = item.find_last_not_of(" \t");
                if (start != std::string::npos && end != std::string::npos) {
                    sub_targets.push_back(item.substr(start, end - start + 1));
                }
            }
            LogicVal rhs_val = eval_expr(passign->rhs.get(), bp.scope);
            std::vector<size_t> net_ids;
            uint32_t total_w = 0;
            for (const auto& st : sub_targets) {
                std::string st_scoped = bp.scope.empty() ? st : (bp.scope + "." + st);
                size_t nid = (size_t)-1;
                if (engine.net_map.count(st_scoped)) nid = engine.net_map.at(st_scoped);
                else if (engine.net_map.count(st)) nid = engine.net_map.at(st);
                net_ids.push_back(nid);
                if (nid != (size_t)-1) total_w += engine.netlist[nid].width;
            }
            uint32_t cur_offset = total_w;
            for (size_t i = 0; i < sub_targets.size(); ++i) {
                size_t nid = net_ids[i];
                if (nid != (size_t)-1) {
                    uint32_t nw = engine.netlist[nid].width;
                    cur_offset = (cur_offset >= nw) ? (cur_offset - nw) : 0;
                    LogicVal slice = rhs_val.extract_slice(cur_offset, nw);
                    auto connected = get_connected_nets(nid);
                    for (size_t cid : connected) {
                        auto& net = engine.netlist[cid];
                        if (!net.has_procedural_assign) {
                            engine.procedural_assign_active_nets.push_back(cid);
                        }
                        net.has_procedural_assign = true;
                        net.procedural_assign_scope = bp.scope;
                        net.set(slice);
                    }
                }
            }
            return true;
        }
        size_t net_id = (size_t)-1;
        std::string scoped_target = bp.scope.empty() ? passign->target : (bp.scope + "." + passign->target);
        if (engine.net_map.find(scoped_target) != engine.net_map.end()) {
            net_id = engine.net_map.at(scoped_target);
        } else if (engine.net_map.find(passign->target) != engine.net_map.end()) {
            net_id = engine.net_map.at(passign->target);
        } else {
            for (const auto& kv : engine.net_map) {
                if (kv.first.size() > passign->target.size() &&
                    kv.first.rfind("." + passign->target) == kv.first.size() - (passign->target.size() + 1)) {
                    net_id = kv.second;
                    break;
                }
            }
        }

        if (net_id != (size_t)-1) {
            LogicVal rhs_val = eval_expr(passign->rhs.get(), bp.scope);
            auto connected = get_connected_nets(net_id);
            for (size_t cid : connected) {
                auto& net = engine.netlist[cid];
                if (!net.has_procedural_assign) {
                    engine.procedural_assign_active_nets.push_back(cid);
                }
                net.has_procedural_assign = true;
                net.procedural_assign_rhs = passign->rhs.get();
                net.procedural_assign_scope = bp.scope;
                LogicVal casted = (net.type_name == "real" || net.type_name == "shortreal")
                    ? rhs_val
                    : LogicOps::cast_width(rhs_val, net.width, net.is_signed && rhs_val.is_signed);
                net.set(casted);
            }
        }
        return true;
    }

    if (auto pdeassign = dynamic_cast<ProceduralDeassignNode*>(stmt)) {
        if (!pdeassign->target.empty() && pdeassign->target.front() == '{' && pdeassign->target.back() == '}') {
            std::string inner = pdeassign->target.substr(1, pdeassign->target.size() - 2);
            std::stringstream ss(inner);
            std::string item;
            while (std::getline(ss, item, ',')) {
                size_t start = item.find_first_not_of(" \t");
                size_t end = item.find_last_not_of(" \t");
                if (start != std::string::npos && end != std::string::npos) {
                    std::string st = item.substr(start, end - start + 1);
                    std::string st_scoped = bp.scope.empty() ? st : (bp.scope + "." + st);
                    size_t nid = (size_t)-1;
                    if (engine.net_map.count(st_scoped)) nid = engine.net_map.at(st_scoped);
                    else if (engine.net_map.count(st)) nid = engine.net_map.at(st);
                    if (nid != (size_t)-1) {
                        auto connected = get_connected_nets(nid);
                        for (size_t cid : connected) {
                            auto& net = engine.netlist[cid];
                            net.has_procedural_assign = false;
                            net.procedural_assign_rhs = nullptr;
                            net.procedural_assign_scope = "";
                            auto it = std::find(engine.procedural_assign_active_nets.begin(), engine.procedural_assign_active_nets.end(), cid);
                            if (it != engine.procedural_assign_active_nets.end()) {
                                engine.procedural_assign_active_nets.erase(it);
                            }
                        }
                    }
                }
            }
            return true;
        }
        size_t net_id = (size_t)-1;
        std::string scoped_target = bp.scope.empty() ? pdeassign->target : (bp.scope + "." + pdeassign->target);
        if (engine.net_map.find(scoped_target) != engine.net_map.end()) {
            net_id = engine.net_map.at(scoped_target);
        } else if (engine.net_map.find(pdeassign->target) != engine.net_map.end()) {
            net_id = engine.net_map.at(pdeassign->target);
        } else {
            for (const auto& kv : engine.net_map) {
                if (kv.first.size() > pdeassign->target.size() &&
                    kv.first.rfind("." + pdeassign->target) == kv.first.size() - (pdeassign->target.size() + 1)) {
                    net_id = kv.second;
                    break;
                }
            }
        }

        if (net_id != (size_t)-1) {
            auto connected = get_connected_nets(net_id);
            for (size_t cid : connected) {
                auto& net = engine.netlist[cid];
                net.has_procedural_assign = false;
                net.procedural_assign_rhs = nullptr;
                net.procedural_assign_scope = "";
                auto it = std::find(engine.procedural_assign_active_nets.begin(), engine.procedural_assign_active_nets.end(), cid);
                if (it != engine.procedural_assign_active_nets.end()) {
                    engine.procedural_assign_active_nets.erase(it);
                }
            }
        }
        return true;
    }
    return false;
}
