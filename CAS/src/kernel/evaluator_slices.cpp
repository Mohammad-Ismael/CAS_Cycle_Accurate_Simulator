#include "evaluator_internal.hpp"

std::vector<size_t> Evaluator::get_connected_nets(size_t start_id) {
    std::vector<size_t> result;
    std::unordered_set<size_t> visited;
    std::queue<size_t> q;
    q.push(start_id);
    visited.insert(start_id);
    while (!q.empty()) {
        size_t curr = q.front();
        q.pop();
        result.push_back(curr);
        for (const auto& bind : engine.slice_bindings) {
            if (bind.src.net_id == curr && visited.find(bind.dst.net_id) == visited.end()) {
                visited.insert(bind.dst.net_id);
                q.push(bind.dst.net_id);
            }
            if (bind.dst.net_id == curr && visited.find(bind.src.net_id) == visited.end()) {
                visited.insert(bind.src.net_id);
                q.push(bind.src.net_id);
            }
        }
    }
    return result;
}

LogicVal Evaluator::read_slice(const NetSliceRef& ref) {
    size_t target_id = (ref.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[ref.net_id] : ref.net_id;
    const auto& net = engine.netlist[target_id];
    const auto& net_val = net.value;
    if (net_val.is_string || net.type_name == "string" || net_val.is_real || net.type_name == "real" || net.type_name == "shortreal") {
        return net_val;
    }
    LogicVal res = net_val.extract_slice(ref.offset, ref.width);
    if (ref.offset == 0 && ref.width == net.width) {
        res.is_signed = net.is_signed;
    }
    return res;
}

void Evaluator::write_slice(const NetSliceRef& ref, const LogicVal& val) {
    size_t target_id = (ref.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[ref.net_id] : ref.net_id;
    auto& target_net = engine.netlist[target_id];
    if (target_net.has_procedural_assign) return;
    LogicVal old_v = target_net.value;
    if (target_net.type_name == "string") {
        if (val == old_v) return;
        target_net.set(val);
        engine.scheduler.notify_net_changed(target_id);
        return;
    }
    if (target_net.type_name == "real" || target_net.type_name == "shortreal" || target_net.value.is_real) {
        target_net.set(val);
        if (target_net.value != old_v) {
            engine.scheduler.notify_net_changed(target_id);
        }
        return;
    }
    LogicVal casted = LogicOps::cast_width(val, ref.width, target_net.is_signed);
#if 0
    if (target_net.kind != NetKind::VAR && target_net.type_name != "string" && !target_net.value.is_real) {
        LogicVal cur_slice = old_v.extract_slice(ref.offset, ref.width);
        uint64_t mask = (ref.width >= 64) ? ~0ULL : ((1ULL << ref.width) - 1);
        uint64_t casted_is_z = (~casted.aval) & casted.bval & mask;
        uint64_t cur_is_not_z = ~((~cur_slice.aval) & cur_slice.bval) & mask;
        uint64_t preserve = casted_is_z & cur_is_not_z;
        if (preserve) {
            casted.aval = (casted.aval & ~preserve) | (cur_slice.aval & preserve);
            casted.bval = (casted.bval & ~preserve) | (cur_slice.bval & preserve);
        }
    }
#endif

    // Strict Value-Change Gating:
    // Mask both old and new values to the exact slice width before checking differences.
    LogicVal old_slice = old_v.extract_slice(ref.offset, ref.width);
    if (old_slice == casted) {
        return;
    }

    auto cur = target_net.value;
    cur.deposit_slice(ref.offset, ref.width, casted);
    if (cur == old_v) {
        return;
    }
    target_net.set(cur);
    if (target_id < engine.scheduler.native_nets_u64.size()) {
        engine.scheduler.native_nets_u64[target_id] = cur.aval;
    }
    if (target_id < engine.alias_members.size()) {
        for (size_t other_id : engine.alias_members[target_id]) {
            if (other_id != target_id && other_id < engine.netlist.size()) {
                engine.netlist[other_id].set(cur);
                if (other_id < engine.scheduler.native_nets_u64.size()) {
                    engine.scheduler.native_nets_u64[other_id] = cur.aval;
                }
            }
        }
    }
    if (target_net.value != old_v) {
        engine.scheduler.notify_net_changed(target_id, &old_v);
    }
}

LogicVal Evaluator::pack_tagged_union_if_needed(const LogicVal& rhs_val, const std::string& target_type, const std::string& target_name, uint32_t target_width, const std::string& scope) {
    if (!rhs_val.is_tagged_union) return rhs_val;
    const PackedStructType* st = expr_eval.find_struct_type_by_member(target_type, rhs_val.tag_member, target_width, scope);
    if (!st && !target_name.empty()) {
        st = expr_eval.find_struct_type_by_member(target_name, rhs_val.tag_member, target_width, scope);
    }
    if (!st) {
        st = expr_eval.find_struct_type_by_member("", rhs_val.tag_member, target_width, scope);
    }
    if (st && st->is_tagged) {
        int mem_idx = st->get_member_index(rhs_val.tag_member);
        if (mem_idx >= 0) {
            LogicVal packed_val = LogicOps::cast_width(rhs_val, st->total_width, false);
            if (st->tag_bits > 0) {
                packed_val.deposit_slice(st->payload_width, st->tag_bits, LogicVal::make_known(st->tag_bits, (uint64_t)mem_idx));
            }
            packed_val.is_tagged_union = false;
            return packed_val;
        }
    }
    return rhs_val;
}

void Evaluator::write_variable(const std::string& var_name, const LogicVal& val, BoundProcess& bp) {
    LogicVal actual_val = val;
    LocalVar* local = nullptr;
    if (expr_eval.get_context().has_active_frame()) {
        local = expr_eval.get_context().lookup_local(var_name);
    }
    if (!local && !bp.call_stack.empty()) {
        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
            local = it->local_frame.get_var(var_name);
            if (local) break;
        }
    }
    if (local) {
        if (local->is_class_handle) {
            local->value = actual_val;
            if (local->is_static && !local->static_key.empty()) {
                engine.procedural_static_vars[local->static_key] = local->value;
            }
            return;
        }
        if (actual_val.is_tagged_union) {
            actual_val = pack_tagged_union_if_needed(actual_val, local->type_name, var_name, local->width, bp.scope);
        }
        if (local->type_name == "string" || local->type_name == "string_t") {
            local->value = actual_val;
            if (local->is_static && !local->static_key.empty()) {
                engine.procedural_static_vars[local->static_key] = local->value;
            }
            return;
        }
        if (local->type_name == "real" || local->type_name == "shortreal" || local->type_name == "real_t" || local->type_name == "shortreal_t" || actual_val.is_real) {
            LogicVal rval;
            rval.width = local->width ? local->width : 64;
            rval.is_real = true;
            rval.real_val = actual_val.to_real();
            local->value = rval;
            if (local->is_static && !local->static_key.empty()) {
                engine.procedural_static_vars[local->static_key] = local->value;
            }
            return;
        }
        local->value = LogicOps::cast_width(actual_val, local->width, local->is_signed && actual_val.is_signed);
        if (local->is_static && !local->static_key.empty()) {
            engine.procedural_static_vars[local->static_key] = local->value;
        }
        return;
    }
    size_t nid = engine.get_net_id(bp.scope, var_name);
    if (nid == (size_t)-1) {
        for (const auto& kv : bp.active_explicit_imports) {
            if (kv.first == var_name) {
                std::string qname = kv.second.first + "::" + kv.second.second;
                if (engine.net_map.count(qname)) {
                    nid = engine.net_map.at(qname);
                    break;
                }
            }
        }
    }
    if (nid == (size_t)-1) {
        for (const auto& pkg : bp.active_wildcard_imports) {
            std::string qname = pkg + "::" + var_name;
            if (engine.net_map.count(qname)) {
                nid = engine.net_map.at(qname);
                break;
            }
        }
    }
    if (nid != (size_t)-1) {
        size_t target_id = (nid < engine.canonical_net_map.size()) ? engine.canonical_net_map[nid] : nid;
        if (actual_val.is_tagged_union) {
            actual_val = pack_tagged_union_if_needed(actual_val, engine.netlist[target_id].type_name, var_name, engine.netlist[target_id].width, bp.scope);
        }
        if (!engine.netlist[target_id].has_procedural_assign) {
            LogicVal old_v = engine.netlist[target_id].value;
            engine.netlist[target_id].set(actual_val);
            if (target_id < engine.scheduler.native_nets_u64.size()) {
                engine.scheduler.native_nets_u64[target_id] = actual_val.aval;
            }
            if (target_id < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[target_id]) {
                    if (other_id != target_id && other_id < engine.netlist.size()) {
                        engine.netlist[other_id].set(actual_val);
                        if (other_id < engine.scheduler.native_nets_u64.size()) {
                            engine.scheduler.native_nets_u64[other_id] = actual_val.aval;
                        }
                    }
                }
            }
            if (engine.netlist[target_id].value != old_v) {
                engine.scheduler.notify_net_changed(target_id, &old_v);
            }
        }
    }
}

void Evaluator::execute_streaming_assign(StreamingConcatNode* slhs, ExpressionNode* rhs, BoundProcess& bp, bool is_nba) {
    if (!slhs || !rhs) return;

    int slice_sz = 1;
    if (slhs->slice_size) {
        LogicVal sz_v = eval_expr(slhs->slice_size.get(), bp.scope);
        slice_sz = (int)sz_v.to_signed();
        if (slice_sz <= 0) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid streaming slice size <= 0 (" + std::to_string(slice_sz) + ") per IEEE 1800-2023 section 11.4.14");
        }
    }

    std::vector<std::pair<bool, bool>> rhs_bits;
    expr_eval.get_stream_bits(rhs, bp.scope, rhs_bits);

    std::vector<std::pair<bool, bool>> stream_bits;
    if (slhs->direction == StreamDirection::LEFT_TO_RIGHT) {
        stream_bits = std::move(rhs_bits);
    } else {
        // RIGHT_TO_LEFT (<<)
        int N = (int)rhs_bits.size();
        std::vector<std::vector<std::pair<bool, bool>>> slices;
        int cur = N;
        while (cur > 0) {
            int start = std::max(0, cur - slice_sz);
            std::vector<std::pair<bool, bool>> sl(rhs_bits.begin() + start, rhs_bits.begin() + cur);
            slices.push_back(sl);
            cur = start;
        }
        for (const auto& sl : slices) {
            stream_bits.insert(stream_bits.end(), sl.begin(), sl.end());
        }
    }

    size_t bit_cursor = 0;
    for (const auto& item_expr : slhs->stream_items) {
        if (!item_expr) continue;

        if (auto id = dynamic_cast<IdentifierNode*>(item_expr.get())) {
            std::string tname = id->name;
            LocalVar* local = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                local = expr_eval.get_context().lookup_local(tname);
            }
            if (!local && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    local = it->local_frame.get_var(tname);
                    if (local) break;
                }
            }

            if (local && local->is_queue) {
                uint32_t elem_w = local->width;
                if (elem_w == 0) elem_w = 8;
                size_t num_elems = (stream_bits.size() > bit_cursor) ? ((stream_bits.size() - bit_cursor) / elem_w) : 0;
                local->queue_data.elements.clear();
                for (size_t e = 0; e < num_elems; ++e) {
                    uint64_t a = 0, b = 0;
                    for (size_t bi = 0; bi < elem_w; ++bi) {
                        if (bit_cursor < stream_bits.size()) {
                            if (stream_bits[bit_cursor].first) a |= (1ULL << (elem_w - 1 - bi));
                            if (stream_bits[bit_cursor].second) b |= (1ULL << (elem_w - 1 - bi));
                            bit_cursor++;
                        }
                    }
                    local->queue_data.elements.push_back(LogicVal(elem_w, a, b, local->is_signed));
                }
                continue;
            }

            if (local && local->is_dynamic_array) {
                uint32_t elem_w = local->width;
                if (elem_w == 0) elem_w = 8;
                size_t num_elems = (stream_bits.size() > bit_cursor) ? ((stream_bits.size() - bit_cursor) / elem_w) : 0;
                local->dyn_array_data.elements.clear();
                for (size_t e = 0; e < num_elems; ++e) {
                    uint64_t a = 0, b = 0;
                    for (size_t bi = 0; bi < elem_w; ++bi) {
                        if (bit_cursor < stream_bits.size()) {
                            if (stream_bits[bit_cursor].first) a |= (1ULL << (elem_w - 1 - bi));
                            if (stream_bits[bit_cursor].second) b |= (1ULL << (elem_w - 1 - bi));
                            bit_cursor++;
                        }
                    }
                    local->dyn_array_data.elements.push_back(LogicVal(elem_w, a, b, local->is_signed));
                }
                continue;
            }

            QueueObject* q = engine.get_queue(tname, bp.scope);
            if (q) {
                uint32_t elem_w = q->elem_width;
                if (elem_w == 0) elem_w = 8;
                size_t num_elems = (stream_bits.size() > bit_cursor) ? ((stream_bits.size() - bit_cursor) / elem_w) : 0;
                q->elements.clear();
                for (size_t e = 0; e < num_elems; ++e) {
                    uint64_t a = 0, b = 0;
                    for (size_t bi = 0; bi < elem_w; ++bi) {
                        if (bit_cursor < stream_bits.size()) {
                            if (stream_bits[bit_cursor].first) a |= (1ULL << (elem_w - 1 - bi));
                            if (stream_bits[bit_cursor].second) b |= (1ULL << (elem_w - 1 - bi));
                            bit_cursor++;
                        }
                    }
                    q->elements.push_back(LogicVal(elem_w, a, b, q->is_signed));
                }
                continue;
            }

            DynamicArrayObject* da = engine.get_dynamic_array(tname, bp.scope);
            if (da) {
                uint32_t elem_w = da->elem_width;
                if (elem_w == 0) elem_w = 8;
                size_t num_elems = (stream_bits.size() > bit_cursor) ? ((stream_bits.size() - bit_cursor) / elem_w) : 0;
                da->elements.clear();
                for (size_t e = 0; e < num_elems; ++e) {
                    uint64_t a = 0, b = 0;
                    for (size_t bi = 0; bi < elem_w; ++bi) {
                        if (bit_cursor < stream_bits.size()) {
                            if (stream_bits[bit_cursor].first) a |= (1ULL << (elem_w - 1 - bi));
                            if (stream_bits[bit_cursor].second) b |= (1ULL << (elem_w - 1 - bi));
                            bit_cursor++;
                        }
                    }
                    da->elements.push_back(LogicVal(elem_w, a, b, da->is_signed));
                }
                continue;
            }

            std::string scoped_tname = bp.scope.empty() ? tname : (bp.scope + "." + tname);
            auto it_mem = engine.memory_map.find(scoped_tname);
            if (it_mem == engine.memory_map.end()) it_mem = engine.memory_map.find(tname);
            if (it_mem != engine.memory_map.end()) {
                auto& mem = it_mem->second;
                for (size_t i = 0; i < mem.words.size(); ++i) {
                    if (bit_cursor >= stream_bits.size()) break;
                    uint32_t ew = mem.word_width;
                    LogicVal val(ew, 0, 0);
                    for (size_t bi = 0; bi < ew; ++bi) {
                        if (bit_cursor < stream_bits.size()) {
                            val.set_bit((uint32_t)(ew - 1 - bi), stream_bits[bit_cursor].first, stream_bits[bit_cursor].second);
                            bit_cursor++;
                        }
                    }
                    val.mask();
                    if (i < mem.words.size()) { mem.words[i] = val; mem.change_counter++; }
                }
                continue;
            }

            if (local) {
                uint32_t w = local->width;
                LogicVal val(w, 0, 0, local->is_signed);
                for (size_t bi = 0; bi < w; ++bi) {
                    if (bit_cursor < stream_bits.size()) {
                        val.set_bit((uint32_t)(w - 1 - bi), stream_bits[bit_cursor].first, stream_bits[bit_cursor].second);
                        bit_cursor++;
                    }
                }
                val.mask();
                local->value = val;
                continue;
            }

            size_t net_id = engine.get_net_id(bp.scope, tname);
            if (net_id != (size_t)-1) {
                uint32_t w = engine.netlist[net_id].width;
                LogicVal val(w, 0, 0, engine.netlist[net_id].is_signed);
                for (size_t bi = 0; bi < w; ++bi) {
                    if (bit_cursor < stream_bits.size()) {
                        val.set_bit((uint32_t)(w - 1 - bi), stream_bits[bit_cursor].first, stream_bits[bit_cursor].second);
                        bit_cursor++;
                    }
                }
                val.mask();
                if (is_nba) {
                    engine.scheduler.queue_nba(net_id, val);
                } else {
                    LogicVal old_v = engine.netlist[net_id].value;
                    engine.netlist[net_id].set(val);
                    if (engine.netlist[net_id].value != old_v) {
                        engine.scheduler.notify_net_changed(net_id);
                    }
                }
                continue;
            }
        }

        if (auto idx_node = dynamic_cast<IndexSelectNode*>(item_expr.get())) {
            std::string tname = idx_node->name;
            LogicVal idx_val = eval_expr(idx_node->msb_expr.get(), bp.scope);
            int64_t idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
            std::string scoped_tname = bp.scope.empty() ? tname : (bp.scope + "." + tname);
            auto it_mem = engine.memory_map.find(scoped_tname);
            if (it_mem == engine.memory_map.end()) it_mem = engine.memory_map.find(tname);
            if (it_mem != engine.memory_map.end()) {
                auto& mem = it_mem->second;
                uint32_t ew = mem.word_width;
                uint64_t a = 0, b = 0;
                for (size_t bi = 0; bi < ew; ++bi) {
                    if (bit_cursor < stream_bits.size()) {
                        if (stream_bits[bit_cursor].first) a |= (1ULL << (ew - 1 - bi));
                        if (stream_bits[bit_cursor].second) b |= (1ULL << (ew - 1 - bi));
                        bit_cursor++;
                    }
                }
                LogicVal new_w(ew, a, b);
                if (mem.get_word(idx) != new_w) {
                    mem.set_word(idx, new_w);
                    engine.scheduler.notify_mem_changed(it_mem->first);
                }
                continue;
            }
        }
    }
}
