#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::writeback_lvalue(ExpressionNode* target, const LogicVal& val, const std::string& scope) {
    if (!target) return val;

    // 1. Direct Identifier: e.g. a
    if (auto id = dynamic_cast<IdentifierNode*>(target)) {
        // Local variable lookup (current context or call stack)
        LocalVar* local = nullptr;
        if (context.has_active_frame()) {
            local = context.lookup_local(id->name);
        }
        if (!local && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                local = it->local_frame.get_var(id->name);
                if (local) break;
            }
        }
        if (local) {
            LogicVal casted = (local->type_name == "string" || local->type_name == "string_t" || val.is_string || local->type_name == "real" || local->type_name == "shortreal" || local->type_name == "real_t" || local->type_name == "shortreal_t" || val.is_real)
                              ? val
                              : LogicOps::cast_width(val, local->width, local->is_signed && val.is_signed);
            if (!val.is_queue_empty_pop && (local->type_name == "bit" || local->type_name == "int" || local->type_name == "byte" ||
                local->type_name == "shortint" || local->type_name == "longint")) {
                casted.bval = 0;
                if (!casted.wide_bval.empty()) {
                    std::fill(casted.wide_bval.begin(), casted.wide_bval.end(), 0ULL);
                }
            }
            local->value = casted;
            return local->value;
        }

        // SVA local variable
        if (current_sva_local_vars && current_sva_local_vars->count(id->name)) {
            (*current_sva_local_vars)[id->name] = val;
            return val;
        }

        // Class property
        if (current_this) {
            if (engine.is_virtual_interface_handle(val.aval)) {
                current_this->set_virtual_interface(id->name, engine.get_vif_handle(val.aval));
            }
            if (current_this->has_virtual_interface(id->name) || current_this->has_property(id->name)) {
                current_this->set_property(id->name, val);
                return val;
            }
        }

        // Net / Variable in netlist
        size_t nid = (id->is_bound && id->cached_net_id != UINT32_MAX && id->cached_net_id < engine.netlist.size())
                     ? id->cached_net_id
                     : engine.get_net_id(scope, id->name);
        if (nid != (size_t)-1) {
            size_t target_id = (nid < engine.canonical_net_map.size()) ? engine.canonical_net_map[nid] : nid;
            LogicVal casted = (engine.netlist[target_id].type_name == "string" || val.is_string || engine.netlist[target_id].type_name == "real" || engine.netlist[target_id].type_name == "shortreal" || val.is_real)
                              ? val
                              : LogicOps::cast_width(val, engine.netlist[target_id].width, engine.netlist[target_id].is_signed && val.is_signed);
            if (!val.is_queue_empty_pop && (engine.netlist[target_id].type_name == "bit" || engine.netlist[target_id].type_name == "int" ||
                engine.netlist[target_id].type_name == "byte" || engine.netlist[target_id].type_name == "shortint" ||
                engine.netlist[target_id].type_name == "longint")) {
                casted.bval = 0;
                if (!casted.wide_bval.empty()) {
                    std::fill(casted.wide_bval.begin(), casted.wide_bval.end(), 0ULL);
                }
            }
            LogicVal old_v = engine.netlist[target_id].value;
            engine.netlist[target_id].set(casted);
            if (target_id < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[target_id]) {
                    if (other_id != target_id && other_id < engine.netlist.size()) {
                        engine.netlist[other_id].set(casted);
                    }
                }
            }
            if (engine.netlist[target_id].value != old_v) {
                engine.scheduler.notify_net_changed(target_id);
            }
            return engine.netlist[target_id].value;
        }
        return val;
    }

    // 2. Member Access: e.g. obj.prop
    if (auto ma = dynamic_cast<MemberAccessNode*>(target)) {
        if (current_this && (ma->var_name == "this" || ma->var_name.empty())) {
            current_this->set_property(ma->member_name, val);
            return val;
        }
        LocalVar* h_local = nullptr;
        if (context.has_active_frame()) h_local = context.lookup_local(ma->var_name);
        if (!h_local && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                h_local = it->local_frame.get_var(ma->var_name);
                if (h_local) break;
            }
        }
        if (h_local && h_local->is_class_handle) {
            auto obj = engine.get_class_object(h_local->value.aval);
            if (obj) {
                obj->set_property(ma->member_name, val);
                return val;
            }
        }
    }

    // 3. Index Select: e.g. a[i] or a[msb:lsb]
    if (auto idx = dynamic_cast<IndexSelectNode*>(target)) {
        LocalVar* local = nullptr;
        if (context.has_active_frame()) local = context.lookup_local(idx->name);
        if (!local && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                local = it->local_frame.get_var(idx->name);
                if (local) break;
            }
        }
        if (local) {
            if (idx->is_part_select && idx->msb_expr && idx->lsb_expr) {
                uint32_t msb = (uint32_t)eval(idx->msb_expr.get(), scope).aval;
                uint32_t lsb = (uint32_t)eval(idx->lsb_expr.get(), scope).aval;
                if (msb < lsb) std::swap(msb, lsb);
                uint32_t slice_w = msb - lsb + 1;
                local->value.deposit_slice(lsb, slice_w, val);
                return local->value.extract_slice(lsb, slice_w);
            } else if (idx->msb_expr) {
                uint32_t bit_idx = (uint32_t)eval(idx->msb_expr.get(), scope).aval;
                local->value.deposit_slice(bit_idx, 1, val);
                return local->value.extract_slice(bit_idx, 1);
            }
        } else {
            size_t nid = engine.get_net_id(scope, idx->name);
            if (nid != (size_t)-1) {
                size_t target_id = (nid < engine.canonical_net_map.size()) ? engine.canonical_net_map[nid] : nid;
                LogicVal old_v = engine.netlist[target_id].value;
                LogicVal new_v = old_v;
                if (idx->is_part_select && idx->msb_expr && idx->lsb_expr) {
                    uint32_t msb = (uint32_t)eval(idx->msb_expr.get(), scope).aval;
                    uint32_t lsb = (uint32_t)eval(idx->lsb_expr.get(), scope).aval;
                    if (msb < lsb) std::swap(msb, lsb);
                    uint32_t slice_w = msb - lsb + 1;
                    new_v.deposit_slice(lsb, slice_w, val);
                    engine.netlist[target_id].set(new_v);
                    if (engine.netlist[target_id].value != old_v) engine.scheduler.notify_net_changed(target_id);
                    return engine.netlist[target_id].value.extract_slice(lsb, slice_w);
                } else if (idx->msb_expr) {
                    uint32_t bit_idx = (uint32_t)eval(idx->msb_expr.get(), scope).aval;
                    new_v.deposit_slice(bit_idx, 1, val);
                    engine.netlist[target_id].set(new_v);
                    if (engine.netlist[target_id].value != old_v) engine.scheduler.notify_net_changed(target_id);
                    return engine.netlist[target_id].value.extract_slice(bit_idx, 1);
                }
            }
        }
    }

    return val;
}

bool ExprEvaluator::get_array_elements(const std::string& var_name, const std::string& scope,
                                       std::vector<LogicVal>& out_elements, uint32_t& out_elem_width, bool& out_is_signed) {
    out_elements.clear();
    out_elem_width = 32;
    out_is_signed = false;

    // 1. Check local variable
    if (context.has_active_frame()) {
        LocalVar* loc = context.lookup_local(var_name);
        if (loc) {
            if (loc->is_dynamic_array) {
                out_elements = loc->dyn_array_data.elements;
                out_elem_width = loc->dyn_array_data.elem_width;
                out_is_signed = loc->dyn_array_data.is_signed;
                return true;
            }
            if (loc->is_queue) {
                out_elements.assign(loc->queue_data.elements.begin(), loc->queue_data.elements.end());
                out_elem_width = loc->queue_data.elem_width;
                out_is_signed = loc->queue_data.is_signed;
                return true;
            }
            if (loc->is_unpacked_array) {
                out_elements = loc->unpacked_elements;
                out_elem_width = loc->elem_width;
                out_is_signed = loc->is_signed;
                return true;
            }
        }
    }

    // 2. Check call stack
    if (current_bp && !current_bp->call_stack.empty()) {
        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
            LocalVar* loc = it->local_frame.get_var(var_name);
            if (loc) {
                if (loc->is_dynamic_array) {
                    out_elements = loc->dyn_array_data.elements;
                    out_elem_width = loc->dyn_array_data.elem_width;
                    out_is_signed = loc->dyn_array_data.is_signed;
                    return true;
                }
                if (loc->is_queue) {
                    out_elements.assign(loc->queue_data.elements.begin(), loc->queue_data.elements.end());
                    out_elem_width = loc->queue_data.elem_width;
                    out_is_signed = loc->queue_data.is_signed;
                    return true;
                }
                if (loc->is_unpacked_array) {
                    out_elements = loc->unpacked_elements;
                    out_elem_width = loc->elem_width;
                    out_is_signed = loc->is_signed;
                    return true;
                }
            }
        }
    }

    // 2.5 Check current_this dynamic arrays
    if (current_this) {
        auto it = current_this->dynamic_arrays.find(var_name);
        if (it != current_this->dynamic_arrays.end()) {
            out_elements = it->second.elements;
            out_elem_width = it->second.elem_width;
            out_is_signed = it->second.is_signed;
            return true;
        }
    }

    // 3. Check engine dynamic array
    DynamicArrayObject* da = engine.get_dynamic_array(var_name, scope);
    if (!da) {
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            auto pos = cur_s.rfind('.');
            if (pos != std::string::npos) {
                cur_s = cur_s.substr(0, pos);
                da = engine.get_dynamic_array(var_name, cur_s);
                if (da) break;
            } else {
                break;
            }
        }
    }
    if (da) {
        out_elements = da->elements;
        out_elem_width = da->elem_width;
        out_is_signed = da->is_signed;
        return true;
    }

    // 4. Check engine queue
    QueueObject* q = engine.get_queue(var_name, scope);
    if (!q) {
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            auto pos = cur_s.rfind('.');
            if (pos != std::string::npos) {
                cur_s = cur_s.substr(0, pos);
                q = engine.get_queue(var_name, cur_s);
                if (q) break;
            } else {
                break;
            }
        }
    }
    if (q) {
        out_elements.assign(q->elements.begin(), q->elements.end());
        out_elem_width = q->elem_width;
        out_is_signed = q->is_signed;
        return true;
    }

    // 5. Check engine memory (unpacked array)
    std::string s_id = scope.empty() ? var_name : (scope + "." + var_name);
    std::string mem_key = "";
    if (engine.memory_map.find(s_id) != engine.memory_map.end()) mem_key = s_id;
    else if (engine.memory_map.find(var_name) != engine.memory_map.end()) mem_key = var_name;
    else {
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            auto pos = cur_s.rfind('.');
            if (pos != std::string::npos) {
                cur_s = cur_s.substr(0, pos);
                if (engine.memory_map.find(cur_s + "." + var_name) != engine.memory_map.end()) {
                    mem_key = cur_s + "." + var_name;
                    break;
                }
            } else {
                break;
            }
        }
    }
    if (!mem_key.empty()) {
        auto& mem = engine.memory_map.at(mem_key);
        out_elements.reserve(mem.words.size());
        for (size_t i = 0; i < mem.words.size(); ++i) {
            out_elements.push_back(mem.get_raw_word(i));
        }
        out_elem_width = mem.word_width;
        out_is_signed = false;
        return true;
    }

    // 6. Check engine associative array
    AssociativeArrayObject* assoc = engine.get_assoc_array(var_name, scope);
    if (!assoc) {
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            auto pos = cur_s.rfind('.');
            if (pos != std::string::npos) {
                cur_s = cur_s.substr(0, pos);
                assoc = engine.get_assoc_array(var_name, cur_s);
                if (assoc) break;
            } else {
                break;
            }
        }
    }
    if (assoc) {
        for (const auto& pair : assoc->elements) {
            out_elements.push_back(pair.second);
        }
        for (const auto& pair : assoc->str_elements) {
            out_elements.push_back(pair.second);
        }
        out_elem_width = assoc->val_width;
        out_is_signed = assoc->is_signed;
        return true;
    }

    return false;
}

LogicVal ExprEvaluator::eval_array_reduction(
    const std::string& method,
    const std::vector<LogicVal>& elements,
    uint32_t elem_width,
    bool is_signed,
    ExpressionNode* with_expr,
    const std::string& iter_name,
    const std::string& scope) {

    if (elements.empty()) {
        if (method == "product") {
            return LogicVal::make_known(elem_width, 1, is_signed);
        }
        return LogicVal::make_known(elem_width, 0, is_signed);
    }

    LogicVal acc;
    bool has_acc = false;

    for (size_t i = 0; i < elements.size(); ++i) {
        LogicVal val = elements[i];
        if (with_expr) {
            context.push_frame("with_frame");
            context.declare_local(iter_name, elem_width, is_signed);
            context.set_local_value(iter_name, elements[i]);
            context.declare_local(iter_name + ".index", 32, false);
            context.set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)i));
            context.declare_local(iter_name + "_index", 32, false);
            context.set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)i));
            context.declare_local("index", 32, false);
            context.set_local_value("index", LogicVal::make_known(32, (uint64_t)i));
            val = eval(with_expr, scope);
            context.pop_frame();
        }

        if (!has_acc) {
            acc = val;
            has_acc = true;
            continue;
        }

        uint32_t res_width = val.width;
        bool res_signed = val.is_signed;
        uint64_t mask = (res_width >= 64) ? ~0ULL : ((1ULL << res_width) - 1);

        if (method == "sum") {
            if (acc.is_unknown() || val.is_unknown()) {
                acc = LogicVal::make_x(res_width);
            } else {
                uint64_t total = (acc.aval + val.aval) & mask;
                acc = LogicVal::make_known(res_width, total, res_signed);
            }
        } else if (method == "product") {
            if (acc.is_unknown() || val.is_unknown()) {
                acc = LogicVal::make_x(res_width);
            } else {
                uint64_t prod = (acc.aval * val.aval) & mask;
                acc = LogicVal::make_known(res_width, prod, res_signed);
            }
        } else if (method == "and") {
            acc = LogicOps::bitwise_and(acc, val);
            acc.width = res_width;
            acc.mask();
        } else if (method == "or") {
            acc = LogicOps::bitwise_or(acc, val);
            acc.width = res_width;
            acc.mask();
        } else if (method == "xor") {
            acc = LogicOps::bitwise_xor(acc, val);
            acc.width = res_width;
            acc.mask();
        }
    }

    return acc;
}

std::vector<LogicVal> ExprEvaluator::eval_array_locator(
    const std::string& method,
    const std::vector<LogicVal>& elements,
    uint32_t elem_width,
    bool is_signed,
    ExpressionNode* with_expr,
    const std::string& iter_name,
    const std::string& scope) {

    std::vector<LogicVal> result;
    if (elements.empty()) return result;

    if (method == "min" || method == "max") {
        bool is_min = (method == "min");
        std::vector<LogicVal> keys(elements.size());
        LogicVal best_key;

        for (size_t i = 0; i < elements.size(); ++i) {
            LogicVal key = elements[i];
            if (with_expr) {
                context.push_frame("with_frame");
                context.declare_local(iter_name, elem_width, is_signed);
                context.set_local_value(iter_name, elements[i]);
                context.declare_local(iter_name + ".index", 32, false);
                context.set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local(iter_name + "_index", 32, false);
                context.set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local("index", 32, false);
                context.set_local_value("index", LogicVal::make_known(32, (uint64_t)i));
                key = eval(with_expr, scope);
                context.pop_frame();
            }
            keys[i] = key;

            if (i == 0) {
                best_key = key;
            } else {
                bool better = false;
                if (key.is_string && best_key.is_string) {
                    better = is_min ? (key.str_val < best_key.str_val) : (key.str_val > best_key.str_val);
                } else if (is_signed) {
                    int64_t s_cur = (int64_t)LogicOps::cast_width(key, 64, true).aval;
                    int64_t s_best = (int64_t)LogicOps::cast_width(best_key, 64, true).aval;
                    better = is_min ? (s_cur < s_best) : (s_cur > s_best);
                } else {
                    better = is_min ? (key.aval < best_key.aval) : (key.aval > best_key.aval);
                }
                if (better) {
                    best_key = key;
                }
            }
        }
        for (size_t i = 0; i < elements.size(); ++i) {
            bool eq = false;
            if (keys[i].is_string && best_key.is_string) {
                eq = (keys[i].str_val == best_key.str_val);
            } else if (is_signed) {
                int64_t s_cur = (int64_t)LogicOps::cast_width(keys[i], 64, true).aval;
                int64_t s_best = (int64_t)LogicOps::cast_width(best_key, 64, true).aval;
                eq = (s_cur == s_best);
            } else {
                eq = (keys[i].aval == best_key.aval && keys[i].bval == best_key.bval);
            }
            if (eq) {
                result.push_back(elements[i]);
            }
        }
        return result;
    }

    if (method == "unique" || method == "unique_index") {
        std::vector<LogicVal> seen_keys;
        for (size_t i = 0; i < elements.size(); ++i) {
            LogicVal key = elements[i];
            if (with_expr) {
                context.push_frame("with_frame");
                context.declare_local(iter_name, elem_width, is_signed);
                context.set_local_value(iter_name, elements[i]);
                context.declare_local(iter_name + ".index", 32, false);
                context.set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local(iter_name + "_index", 32, false);
                context.set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local("index", 32, false);
                context.set_local_value("index", LogicVal::make_known(32, (uint64_t)i));
                key = eval(with_expr, scope);
                context.pop_frame();
            }
            bool already_seen = false;
            for (const auto& sk : seen_keys) {
                if (key.is_string && sk.is_string) {
                    if (key.str_val == sk.str_val) {
                        already_seen = true;
                        break;
                    }
                } else if (key.aval == sk.aval && key.bval == sk.bval) {
                    already_seen = true;
                    break;
                }
            }
            if (!already_seen) {
                seen_keys.push_back(key);
                if (method == "unique_index") {
                    result.push_back(LogicVal::make_known(32, (uint64_t)i));
                } else {
                    result.push_back(elements[i]);
                }
            }
        }
        return result;
    }

    if (method == "find" || method == "find_index" ||
        method == "find_first" || method == "find_last" ||
        method == "find_first_index" || method == "find_last_index") {

        for (size_t i = 0; i < elements.size(); ++i) {
            bool matches = true;
            if (with_expr) {
                context.push_frame("with_frame");
                context.declare_local(iter_name, elem_width, is_signed);
                context.set_local_value(iter_name, elements[i]);
                context.declare_local(iter_name + ".index", 32, false);
                context.set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local(iter_name + "_index", 32, false);
                context.set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)i));
                context.declare_local("index", 32, false);
                context.set_local_value("index", LogicVal::make_known(32, (uint64_t)i));
                LogicVal cond = eval(with_expr, scope);
                context.pop_frame();
                matches = (!cond.is_unknown() && cond.aval != 0);
            }

            if (matches) {
                LogicVal item_val = (method == "find_index" || method == "find_first_index" || method == "find_last_index")
                                    ? LogicVal::make_known(32, i)
                                    : elements[i];
                if (method == "find_first" || method == "find_first_index") {
                    result.push_back(item_val);
                    return result;
                }
                if (method == "find_last" || method == "find_last_index") {
                    result.clear();
                    result.push_back(item_val);
                } else {
                    result.push_back(item_val);
                }
            }
        }
        return result;
    }

    return result;
}

const PackedStructType* ExprEvaluator::find_struct_type(const std::string& type_name, const std::string& scope) const {
    if (type_name.empty()) return nullptr;
    if (type_name == "logic" || type_name == "bit" || type_name == "reg" || type_name == "wire" ||
        type_name == "int" || type_name == "integer" || type_name == "byte" || type_name == "shortint" ||
        type_name == "longint" || type_name == "time" || type_name == "real" || type_name == "shortreal" ||
        type_name == "string" || type_name == "void") return nullptr;

    static thread_local std::unordered_map<std::string, const PackedStructType*> s_full_type_cache;
    std::string cache_key;
    cache_key.reserve(scope.size() + type_name.size() + 1);
    cache_key.append(scope);
    cache_key.push_back('\0');
    cache_key.append(type_name);
    auto kit = s_full_type_cache.find(cache_key);
    if (kit != s_full_type_cache.end()) return kit->second;

    auto do_lookup = [&]() -> const PackedStructType* {
        // 1. Check scoped name
        if (!scope.empty()) {
            std::string cur_s = scope;
            while (true) {
                std::string scoped = cur_s.empty() ? type_name : (cur_s + "." + type_name);
                auto it = engine.struct_types.find(scoped);
                if (it != engine.struct_types.end()) return &it->second;
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
        }

        // 2. Check direct type name
        auto it = engine.struct_types.find(type_name);
        if (it != engine.struct_types.end()) return &it->second;

        // 3. Fast cached suffix match with zero allocations
        std::string_view tn = type_name;
        for (const auto& pair : engine.struct_types) {
            std::string_view k = pair.first;
            if (k.size() > tn.size()) {
                if (k[k.size() - tn.size() - 1] == '.') {
                    if (k.substr(k.size() - tn.size()) == tn) {
                        return &pair.second;
                    }
                } else if (k.size() > tn.size() + 1 && k[k.size() - tn.size() - 2] == ':' && k[k.size() - tn.size() - 1] == ':') {
                    if (k.substr(k.size() - tn.size()) == tn) {
                        return &pair.second;
                    }
                }
            }
        }
        return nullptr;
    };

    const PackedStructType* res = do_lookup();
    s_full_type_cache[std::move(cache_key)] = res;
    return res;
}

const PackedStructType* ExprEvaluator::find_struct_type_by_member(
    const std::string& type_name,
    const std::string& member_name,
    uint32_t width,
    const std::string& scope
) const {
    const PackedStructType* st = find_struct_type(type_name, scope);
    if (st && (width == 0 || st->total_width == width || st->is_tagged) && (!member_name.empty() ? (st->get_member(member_name) != nullptr) : true)) {
        return st;
    }
    if (!member_name.empty()) {
        if (!type_name.empty() && width > 0) {
            std::string bare_tn = type_name;
            auto col = bare_tn.rfind("::");
            if (col != std::string::npos) bare_tn = bare_tn.substr(col + 2);
            auto dot = bare_tn.rfind('.');
            if (dot != std::string::npos) bare_tn = bare_tn.substr(dot + 1);
            for (const auto& pair : engine.struct_types) {
                if ((pair.second.total_width == width || pair.second.is_tagged) && pair.second.get_member(member_name)) {
                    if (pair.first == bare_tn ||
                        (pair.first.size() > bare_tn.size() &&
                         (pair.first[pair.first.size() - bare_tn.size() - 1] == '.' || pair.first[pair.first.size() - bare_tn.size() - 1] == ':') &&
                         pair.first.compare(pair.first.size() - bare_tn.size(), bare_tn.size(), bare_tn) == 0)) {
                        return &pair.second;
                    }
                }
            }
        }
        static thread_local std::unordered_map<std::string, const PackedStructType*> s_member_type_cache;
        std::string mkey;
        mkey.reserve(member_name.size() + 16);
        mkey.append(member_name);
        mkey.push_back('\0');
        mkey.append(std::to_string(width));
        auto it = s_member_type_cache.find(mkey);
        if (it != s_member_type_cache.end()) return it->second;

        const PackedStructType* found = nullptr;
        for (const auto& pair : engine.struct_types) {
            if ((width == 0 || pair.second.total_width == width || pair.second.is_tagged) && pair.second.get_member(member_name)) {
                found = &pair.second;
                break;
            }
        }
        s_member_type_cache[std::move(mkey)] = found;
        if (found) return found;
    }
    return st;
}

const PackedStructType* ExprEvaluator::infer_struct_for_pattern(UnpackedConcatNode* ucat, const std::string& scope) const {
    if (!ucat) return nullptr;

    std::vector<std::string> named_members;
    for (const auto& elem : ucat->elements) {
        if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
            if (!pm->member_name.empty() && pm->member_name != "default") {
                named_members.push_back(pm->member_name);
            }
        }
    }

    if (named_members.empty()) {
        return nullptr;
    }

    auto matches_all = [&](const PackedStructType& st) -> bool {
        for (const auto& mname : named_members) {
            if (!st.get_member(mname)) return false;
        }
        return true;
    };

    // 1. First priority: search in scope
    if (!scope.empty()) {
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            for (const auto& pair : engine.struct_types) {
                if (pair.first.rfind(cur_s, 0) == 0) {
                    if (matches_all(pair.second)) {
                        return &pair.second;
                    }
                }
            }
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) break;
            cur_s = cur_s.substr(0, dot);
        }
    }

    // 2. Second priority: any struct_types entry that matches
    const PackedStructType* best_st = nullptr;
    for (const auto& pair : engine.struct_types) {
        if (matches_all(pair.second)) {
            if (!best_st || pair.second.members.size() < best_st->members.size() ||
                (pair.second.members.size() == best_st->members.size() && pair.second.total_width > best_st->total_width)) {
                best_st = &pair.second;
            }
        }
    }
    if (best_st) return best_st;

    return nullptr;
}

LogicVal ExprEvaluator::eval_struct_pattern(UnpackedConcatNode* ucat, const PackedStructType& st, const std::string& scope) {
    LogicVal res(st.total_width, 0, 0, st.is_signed);

    // 1. Process 'default:' member if present
    ExpressionNode* default_expr = nullptr;
    for (const auto& elem : ucat->elements) {
        if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
            if (pm->member_name == "default") {
                default_expr = pm->value.get();
                break;
            }
        }
    }

    if (default_expr) {
        LogicVal def_val = eval(default_expr, scope);
        for (const auto& sm : st.members) {
            LogicVal casted = LogicOps::cast_width(def_val, sm.width, sm.is_signed);
            res.deposit_slice(sm.offset, sm.width, casted);
        }
    }

    // 2. Process all elements (by-name or positional)
    size_t pos_idx = 0;
    for (const auto& elem : ucat->elements) {
        if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
            if (pm->member_name == "default") {
                continue;
            }
            if (!pm->member_name.empty()) {
                const StructMember* sm = st.get_member(pm->member_name);
                if (sm) {
                    LogicVal m_val = eval(pm->value.get(), scope);
                    m_val = LogicOps::cast_width(m_val, sm->width, sm->is_signed);
                    res.deposit_slice(sm->offset, sm->width, m_val);
                }
            } else {
                if (pos_idx < st.members.size()) {
                    const auto& sm = st.members[pos_idx++];
                    LogicVal m_val;
                    if (auto sub_uc = dynamic_cast<UnpackedConcatNode*>(pm->value.get())) {
                        const PackedStructType* sub_st = !sm.type_name.empty() ? find_struct_type(sm.type_name, scope) : nullptr;
                        if (sub_st) m_val = eval_struct_pattern(sub_uc, *sub_st, scope);
                        else m_val = eval(pm->value.get(), scope);
                    } else {
                        m_val = eval(pm->value.get(), scope);
                    }
                    m_val = LogicOps::cast_width(m_val, sm.width, sm.is_signed);
                    res.deposit_slice(sm.offset, sm.width, m_val);
                }
            }
        } else {
            if (pos_idx < st.members.size()) {
                const auto& sm = st.members[pos_idx++];
                LogicVal m_val;
                if (auto sub_uc = dynamic_cast<UnpackedConcatNode*>(elem.get())) {
                    const PackedStructType* sub_st = !sm.type_name.empty() ? find_struct_type(sm.type_name, scope) : nullptr;
                    if (sub_st) m_val = eval_struct_pattern(sub_uc, *sub_st, scope);
                    else m_val = eval(elem.get(), scope);
                } else {
                    m_val = eval(elem.get(), scope);
                }
                m_val = LogicOps::cast_width(m_val, sm.width, sm.is_signed);
                res.deposit_slice(sm.offset, sm.width, m_val);
            }
        }
    }

    return res;
}

std::vector<LogicVal> ExprEvaluator::eval_array_expr(ExpressionNode* expr, const std::string& scope) {
    if (!expr) return {};

    if (auto scast = dynamic_cast<StaticCastExprNode*>(expr)) {
        return eval_array_expr(scast->expr.get(), scope);
    }

    if (auto sc = dynamic_cast<StreamingConcatNode*>(expr)) {
        int slice_sz = 1;
        if (sc->slice_size) {
            LogicVal sz_v = eval(sc->slice_size.get(), scope);
            slice_sz = (int)sz_v.to_signed();
            if (slice_sz <= 0) slice_sz = 1;
        }
        std::vector<std::pair<bool, bool>> bits;
        for (const auto& item : sc->stream_items) {
            get_stream_bits(item.get(), scope, bits);
        }
        std::vector<std::pair<bool, bool>> result_bits;
        if (sc->direction == StreamDirection::LEFT_TO_RIGHT) {
            result_bits = std::move(bits);
        } else {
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
        uint32_t ew = slice_sz > 0 ? (uint32_t)slice_sz : 8;
        std::vector<LogicVal> res;
        for (size_t i = 0; i + ew <= result_bits.size(); i += ew) {
            uint64_t a = 0, b = 0;
            for (size_t bi = 0; bi < ew; ++bi) {
                if (result_bits[i + bi].first) a |= (1ULL << (ew - 1 - bi));
                if (result_bits[i + bi].second) b |= (1ULL << (ew - 1 - bi));
            }
            res.push_back(LogicVal(ew, a, b));
        }
        return res;
    }

    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        std::vector<LogicVal> res;
        for (auto& elem : ucat->elements) {
            if (auto sub_scast = dynamic_cast<StaticCastExprNode*>(elem.get())) {
                if (auto sub_ucat = dynamic_cast<UnpackedConcatNode*>(sub_scast->expr.get())) {
                    const PackedStructType* st_cast = find_struct_type(sub_scast->target_type_name, scope);
                    if (st_cast) {
                        res.push_back(eval_struct_pattern(sub_ucat, *st_cast, scope));
                    } else {
                        auto sub = eval_array_expr(sub_ucat, scope);
                        res.insert(res.end(), sub.begin(), sub.end());
                    }
                    continue;
                }
            }
            if (auto sub_ucat = dynamic_cast<UnpackedConcatNode*>(elem.get())) {
                if (const PackedStructType* st = infer_struct_for_pattern(sub_ucat, scope)) {
                    res.push_back(eval_struct_pattern(sub_ucat, *st, scope));
                } else {
                    auto sub = eval_array_expr(sub_ucat, scope);
                    res.insert(res.end(), sub.begin(), sub.end());
                }
            } else if (auto sub_cat = dynamic_cast<ConcatNode*>(elem.get())) {
                auto sub = eval_array_expr(sub_cat, scope);
                res.insert(res.end(), sub.begin(), sub.end());
            } else if (auto sub_rep = dynamic_cast<ReplicateNode*>(elem.get())) {
                auto sub = eval_array_expr(sub_rep, scope);
                res.insert(res.end(), sub.begin(), sub.end());
            } else if (auto id = dynamic_cast<IdentifierNode*>(elem.get())) {
                std::vector<LogicVal> id_elems;
                uint32_t ew = 32;
                bool sgn = false;
                if (get_array_elements(id->name, scope, id_elems, ew, sgn)) {
                    res.insert(res.end(), id_elems.begin(), id_elems.end());
                } else {
                    res.push_back(eval(elem.get(), scope));
                }
            } else {
                LogicVal v = eval(elem.get(), scope);
                if (v.is_unpacked) {
                    res.insert(res.end(), v.unpacked_elements.begin(), v.unpacked_elements.end());
                } else {
                    res.push_back(v);
                }
            }
        }
        return res;
    }

    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        std::vector<LogicVal> res;
        for (auto& elem : cat->elements) {
            if (auto sub_ucat = dynamic_cast<UnpackedConcatNode*>(elem.get())) {
                if (const PackedStructType* st = infer_struct_for_pattern(sub_ucat, scope)) {
                    res.push_back(eval_struct_pattern(sub_ucat, *st, scope));
                } else {
                    auto sub = eval_array_expr(sub_ucat, scope);
                    res.insert(res.end(), sub.begin(), sub.end());
                }
            } else if (auto sub_cat = dynamic_cast<ConcatNode*>(elem.get())) {
                auto sub = eval_array_expr(sub_cat, scope);
                res.insert(res.end(), sub.begin(), sub.end());
            } else if (auto sub_rep = dynamic_cast<ReplicateNode*>(elem.get())) {
                auto sub = eval_array_expr(sub_rep, scope);
                res.insert(res.end(), sub.begin(), sub.end());
            } else if (auto id = dynamic_cast<IdentifierNode*>(elem.get())) {
                std::vector<LogicVal> id_elems;
                uint32_t ew = 32;
                bool sgn = false;
                if (get_array_elements(id->name, scope, id_elems, ew, sgn)) {
                    res.insert(res.end(), id_elems.begin(), id_elems.end());
                } else {
                    res.push_back(eval(elem.get(), scope));
                }
            } else {
                LogicVal v = eval(elem.get(), scope);
                if (v.is_unpacked) {
                    res.insert(res.end(), v.unpacked_elements.begin(), v.unpacked_elements.end());
                } else {
                    res.push_back(v);
                }
            }
        }
        return res;
    }

    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        LogicVal count_val = eval(rep->count_expr.get(), scope);
        int64_t count = count_val.is_unknown() ? 0 : (int64_t)count_val.aval;
        std::vector<LogicVal> inner_elems;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(rep->target_expr.get())) {
            inner_elems = eval_array_expr(ucat, scope);
        } else if (auto cat = dynamic_cast<ConcatNode*>(rep->target_expr.get())) {
            inner_elems = eval_array_expr(cat, scope);
        } else if (auto id = dynamic_cast<IdentifierNode*>(rep->target_expr.get())) {
            uint32_t ew = 32;
            bool sgn = false;
            if (!get_array_elements(id->name, scope, inner_elems, ew, sgn)) {
                inner_elems.push_back(eval(id, scope));
            }
        } else {
            LogicVal v = eval(rep->target_expr.get(), scope);
            if (v.is_unpacked) {
                inner_elems = v.unpacked_elements;
            } else {
                inner_elems.push_back(v);
            }
        }
        std::vector<LogicVal> res;
        if (count > 0) {
            res.reserve(inner_elems.size() * (size_t)count);
            for (int64_t i = 0; i < count; ++i) {
                res.insert(res.end(), inner_elems.begin(), inner_elems.end());
            }
        }
        return res;
    }

    if (auto mc = dynamic_cast<MethodCallNode*>(expr)) {
        std::vector<LogicVal> elements;
        uint32_t elem_width = 32;
        bool is_signed = false;
        if (get_array_elements(mc->var_name, scope, elements, elem_width, is_signed)) {
            std::string iter_name = "item";
            if (!mc->args.empty()) {
                if (auto id = dynamic_cast<IdentifierNode*>(mc->args[0].get())) {
                    iter_name = id->name;
                }
            }
            if (mc->method_name == "min" || mc->method_name == "max" ||
                mc->method_name == "unique" || mc->method_name == "unique_index" ||
                mc->method_name == "find" || mc->method_name == "find_index" ||
                mc->method_name == "find_first" || mc->method_name == "find_last" ||
                mc->method_name == "find_first_index" || mc->method_name == "find_last_index") {
                return eval_array_locator(mc->method_name, elements, elem_width, is_signed, mc->with_expr.get(), iter_name, scope);
            }
        }
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        LogicVal v = eval(idx, scope);
        if (v.is_unpacked) {
            return v.unpacked_elements;
        }
        if (idx->is_part_select && idx->lsb_expr) {
            std::vector<LogicVal> elements;
            uint32_t elem_width = 32;
            bool is_signed = false;
            if (get_array_elements(idx->name, scope, elements, elem_width, is_signed)) {
                bool is_q = engine.is_queue(idx->name, scope);
                if (!is_q && context.has_active_frame()) {
                    LocalVar* lq = context.lookup_local(idx->name);
                    if (lq && lq->is_queue) is_q = true;
                }
                if (!is_q && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        LocalVar* lq = it->local_frame.get_var(idx->name);
                        if (lq && lq->is_queue) { is_q = true; break; }
                    }
                }
                struct DollarGuard {
                    std::vector<int64_t>& s;
                    DollarGuard(std::vector<int64_t>& stk, int64_t val) : s(stk) { s.push_back(val); }
                    ~DollarGuard() { s.pop_back(); }
                };
                std::unique_ptr<DollarGuard> dg;
                if (is_q) {
                    dg = std::make_unique<DollarGuard>(queue_dollar_stack, (int64_t)elements.size() - 1);
                }
                int64_t msb = (int64_t)eval(idx->msb_expr.get(), scope).to_signed();
                int64_t lsb = (int64_t)eval(idx->lsb_expr.get(), scope).to_signed();
                std::vector<LogicVal> slice;
                if (is_q) {
                    if (msb <= lsb) {
                        int64_t start = std::max<int64_t>(0, msb);
                        int64_t end = std::min<int64_t>((int64_t)elements.size() - 1, lsb);
                        for (int64_t i = start; i <= end; ++i) {
                            slice.push_back(elements[i]);
                        }
                    }
                    return slice;
                }
                if (msb <= lsb) {
                    for (int64_t i = msb; i <= lsb; ++i) {
                        if (i >= 0 && (size_t)i < elements.size()) slice.push_back(elements[i]);
                        else slice.push_back(LogicVal::make_x(elem_width));
                    }
                } else {
                    for (int64_t i = msb; i >= lsb; --i) {
                        if (i >= 0 && (size_t)i < elements.size()) slice.push_back(elements[i]);
                        else slice.push_back(LogicVal::make_x(elem_width));
                    }
                }
                return slice;
            }
        } else {
            LogicVal v = eval(idx, scope);
            if (v.is_unpacked) {
                return v.unpacked_elements;
            }
        }
    }

    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        std::vector<LogicVal> elements;
        uint32_t elem_width = 32;
        bool is_signed = false;
        if (get_array_elements(id->name, scope, elements, elem_width, is_signed)) {
            return elements;
        }
    }

    if (auto mem = dynamic_cast<MemberAccessNode*>(expr)) {
        std::vector<LogicVal> elements;
        uint32_t elem_width = 32;
        bool is_signed = false;
        if (get_array_elements(mem->var_name, scope, elements, elem_width, is_signed)) {
            if (mem->member_name == "min" || mem->member_name == "max" ||
                mem->member_name == "unique" || mem->member_name == "unique_index" ||
                mem->member_name == "find" || mem->member_name == "find_index" ||
                mem->member_name == "find_first" || mem->member_name == "find_last" ||
                mem->member_name == "find_first_index" || mem->member_name == "find_last_index") {
                return eval_array_locator(mem->member_name, elements, elem_width, is_signed, nullptr, "item", scope);
            }
        }
    }

    LogicVal v = eval(expr, scope);
    if (v.is_unpacked) {
        return v.unpacked_elements;
    }

    return {};
}

std::string ExprEvaluator::resolve_canonical_type(ExpressionNode* target_expr, const std::string& explicit_type_str, const std::string& scope, const std::string& context_name) {
    std::string sec_ref = (context_name == "type()") ? "6.23" : "20.6";

    // 1. If explicit type keyword / dimension was parsed
    if (!explicit_type_str.empty()) {
        return explicit_type_str;
    }

    if (!target_expr) {
        if (context_name == "type()") {
            throw std::runtime_error("[CAS-DTINPCIL] type() requires an argument per IEEE 1800-2023 section 6.23");
        } else {
            throw std::runtime_error("[CAS-DTINPCIL] $typename requires exactly one argument per IEEE 1800-2023 section 20.6");
        }
    }

    auto format_udt = [&](const std::string& type_name) -> std::string {
        if (type_name.empty()) return "";
        std::string unqualified = type_name;
        std::string explicit_pkg = "";
        auto cpos = type_name.rfind("::");
        if (cpos != std::string::npos) {
            explicit_pkg = type_name.substr(0, cpos);
            unqualified = type_name.substr(cpos + 2);
        }

        // 1. Search in package_defs
        for (const auto& kv : engine.package_defs) {
            const auto& pkg = kv.second;
            if (!explicit_pkg.empty() && pkg->name != explicit_pkg) continue;

            if (pkg->enum_typedefs.count(unqualified)) {
                return "enum " + pkg->name + "::" + unqualified;
            }
            if (pkg->struct_typedefs.count(unqualified)) {
                return "struct " + pkg->name + "::" + unqualified;
            }
            if (pkg->class_map.count(unqualified) || engine.is_class(pkg->name + "::" + unqualified)) {
                return "class " + pkg->name + "::" + unqualified;
            }
            for (const auto& td : pkg->typedefs) {
                if (td->type_name == unqualified) {
                    if (td->enum_type) return "enum " + pkg->name + "::" + unqualified;
                    if (td->struct_type) return "struct " + pkg->name + "::" + unqualified;
                }
            }
        }

        // 2. Search class definitions
        if (engine.is_class(type_name) || engine.is_class(unqualified)) {
            const ClassNode* cdef = engine.get_class_def(type_name);
            if (!cdef) cdef = engine.get_class_def(unqualified);
            if (cdef) {
                for (const auto& kv : engine.package_defs) {
                    if (kv.second->class_map.count(cdef->name) || kv.second->class_map.count(unqualified)) {
                        return "class " + kv.second->name + "::" + unqualified;
                    }
                }
                return "class " + cdef->name;
            }
        }

        // 3. Search enum_types / struct_types in engine
        if (engine.enum_types.count(type_name) || engine.enum_types.count(unqualified)) {
            return "enum " + (explicit_pkg.empty() ? unqualified : type_name);
        }
        if (engine.struct_types.count(type_name) || engine.struct_types.count(unqualified)) {
            return "struct " + (explicit_pkg.empty() ? unqualified : type_name);
        }

        return "";
    };

    // If target is StaticMemberAccessNode (e.g. v3_48_0_0_pkg::state_e)
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(target_expr)) {
        std::string full = sma->class_type_name + "::" + sma->member_name;
        std::string res = format_udt(full);
        if (!res.empty()) return res;
        throw std::runtime_error("[CAS-DTINPCIL] Argument of " + context_name + " cannot be statically resolved to a known data type or netlist signal per IEEE 1800-2023 section " + sec_ref + ": '" + full + "'");
    }

    // If target is IndexSelectNode (e.g. arr[0])
    if (auto idx = dynamic_cast<IndexSelectNode*>(target_expr)) {
        std::string arr_name = idx->name;
        LocalVar* loc = nullptr;
        if (context.has_active_frame()) loc = context.lookup_local(arr_name);
        if (loc) {
            if (loc->is_unpacked_array) {
                if (!loc->type_name.empty()) {
                    std::string fres = format_udt(loc->type_name);
                    if (!fres.empty()) return fres;
                    if (loc->type_name == "int" || loc->type_name == "byte" || loc->type_name == "string" || loc->type_name == "real") {
                        return loc->type_name;
                    }
                }
                if (loc->elem_width == 32) return "int";
                if (loc->elem_width == 8) return "byte";
                if (loc->elem_width > 1) return "logic[" + std::to_string(loc->elem_width - 1) + ":0]";
                return "logic";
            }
            return "logic";
        }
        std::string scoped_mem = scope.empty() ? arr_name : (scope + "." + arr_name);
        if (engine.memory_map.count(scoped_mem)) {
            const auto& mem = engine.memory_map.at(scoped_mem);
            if (mem.word_width == 32) return "int";
            if (mem.word_width == 8) return "byte";
            if (mem.word_width > 1) return "logic[" + std::to_string(mem.word_width - 1) + ":0]";
            return "logic";
        }
        return "logic";
    }

    // If target is MemberAccessNode (e.g. pkt.id)
    if (auto ma = dynamic_cast<MemberAccessNode*>(target_expr)) {
        LogicVal val = eval(ma, scope);
        if (val.is_string) return "string";
        if (val.is_real) return "real";
        if (val.width == 32) return "int";
        if (val.width == 8) return "byte";
        if (val.width > 1) return "logic[" + std::to_string(val.width - 1) + ":0]";
        return "logic";
    }

    // If target is IdentifierNode
    if (auto id = dynamic_cast<IdentifierNode*>(target_expr)) {
        const std::string& name = id->name;

        // 1. Check if name is directly a UDT (enum, struct, class)
        std::string udt_res = format_udt(name);
        if (!udt_res.empty()) {
            return udt_res;
        }

        // 2. Check primitive keyword names
        if (name == "int" || name == "byte" || name == "shortint" || name == "longint" ||
            name == "integer" || name == "time" || name == "string" || name == "real" ||
            name == "shortreal" || name == "realtime" || name == "chandle" || name == "void") {
            return name;
        }
        if (name == "logic" || name == "bit" || name == "reg") {
            return name;
        }

        // 3. Check local variable
        LocalVar* local = nullptr;
        if (context.has_active_frame()) {
            local = context.lookup_local(name);
        }
        if (!local && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                local = it->local_frame.get_var(name);
                if (local) break;
            }
        }

        if (local) {
            if (local->is_class_handle || !local->class_type_name.empty()) {
                std::string cname = local->class_type_name;
                if (local->value.aval != 0) {
                    auto obj = engine.get_class_object(local->value.aval);
                    if (obj && !obj->class_type_name.empty()) cname = obj->class_type_name;
                }
                std::string fres = format_udt(cname);
                if (!fres.empty()) return fres;
                return "class " + cname;
            }
            if (!local->type_name.empty()) {
                std::string fres = format_udt(local->type_name);
                if (!fres.empty()) return fres;
                if (local->type_name == "int" || local->type_name == "byte" || local->type_name == "string" || local->type_name == "real") {
                    return local->type_name;
                }
            }
            if (!local->dimensions.empty()) {
                auto& d = local->dimensions[0];
                return "logic[" + std::to_string(d.left) + ":" + std::to_string(d.right) + "]";
            }
            if (local->width > 1) {
                return "logic[" + std::to_string(local->width - 1) + ":0]";
            }
            return "logic";
        }

        // 4. Check class member if in class method context
        if (current_this) {
            if (current_this->has_property(name)) {
                LogicVal mem = current_this->get_property(name);
                if (mem.is_string) return "string";
                if (mem.is_real) return "real";
                if (current_this->class_def) {
                    auto mdef = current_this->class_def->find_member_var(name);
                    if (mdef && !mdef->class_type_name.empty()) {
                        std::string fres = format_udt(mdef->class_type_name);
                        if (!fres.empty()) return fres;
                        return "class " + mdef->class_type_name;
                    }
                }
                if (mem.width == 32) return "int";
                if (mem.width > 1) return "logic[" + std::to_string(mem.width - 1) + ":0]";
                return "logic";
            }
        }

        // 5. Check netlist signals / ports
        std::string scoped_net = scope.empty() ? name : (scope + "." + name);
        size_t nid = (size_t)-1;
        if (engine.net_map.count(scoped_net)) nid = engine.net_map.at(scoped_net);
        else if (engine.net_map.count(name)) nid = engine.net_map.at(name);

        if (nid != (size_t)-1) {
            const Net& net = engine.netlist[nid];

            if (engine.var_to_enum_type.count(scoped_net)) {
                std::string fres = format_udt(engine.var_to_enum_type.at(scoped_net));
                if (!fres.empty()) return fres;
            } else if (engine.var_to_enum_type.count(name)) {
                std::string fres = format_udt(engine.var_to_enum_type.at(name));
                if (!fres.empty()) return fres;
            }

            if (engine.var_to_struct_type.count(scoped_net)) {
                std::string fres = format_udt(engine.var_to_struct_type.at(scoped_net));
                if (!fres.empty()) return fres;
            } else if (engine.var_to_struct_type.count(name)) {
                std::string fres = format_udt(engine.var_to_struct_type.at(name));
                if (!fres.empty()) return fres;
            }

            if (engine.var_to_class_type.count(scoped_net)) {
                std::string fres = format_udt(engine.var_to_class_type.at(scoped_net));
                if (!fres.empty()) return fres;
            } else if (engine.var_to_class_type.count(name)) {
                std::string fres = format_udt(engine.var_to_class_type.at(name));
                if (!fres.empty()) return fres;
            }

            if (!net.type_name.empty()) {
                std::string fres = format_udt(net.type_name);
                if (!fres.empty()) return fres;
                if (net.type_name == "int" || net.type_name == "byte" || net.type_name == "string" || net.type_name == "real") {
                    return net.type_name;
                }
            }

            if (engine.var_dimensions.count(scoped_net)) {
                auto& vdm = engine.var_dimensions.at(scoped_net);
                if (!vdm.dimensions.empty()) {
                    auto& d = vdm.dimensions[0];
                    std::string base = (net.type_name == "bit") ? "bit" : "logic";
                    return base + "[" + std::to_string(d.left) + ":" + std::to_string(d.right) + "]";
                }
            } else if (engine.var_dimensions.count(name)) {
                auto& vdm = engine.var_dimensions.at(name);
                if (!vdm.dimensions.empty()) {
                    auto& d = vdm.dimensions[0];
                    std::string base = (net.type_name == "bit") ? "bit" : "logic";
                    return base + "[" + std::to_string(d.left) + ":" + std::to_string(d.right) + "]";
                }
            }

            if (net.type_name == "bit") {
                return (net.width > 1) ? ("bit[" + std::to_string(net.width - 1) + ":0]") : "bit";
            }
            if (net.width > 1) {
                return "logic[" + std::to_string(net.width - 1) + ":0]";
            }
            return "logic";
        }

        throw std::runtime_error("[CAS-DTINPCIL] Argument of " + context_name + " cannot be statically resolved to a known data type or netlist signal per IEEE 1800-2023 section " + sec_ref + ": '" + name + "'");
    }

    // 6. Evaluate general expression if possible
    LogicVal val = eval(target_expr, scope);
    if (val.is_string) return "string";
    if (val.is_real) return "real";
    if (val.width == 32) return "int";
    if (val.width > 1) return "logic[" + std::to_string(val.width - 1) + ":0]";
    return "logic";
}

LogicVal ExprEvaluator::eval_typename(TypeNameNode* tn, const std::string& scope) {
    if (!tn) {
        throw std::runtime_error("[CAS-DTINPCIL] $typename requires exactly one argument per IEEE 1800-2023 section 20.6");
    }
    return LogicVal::make_string(resolve_canonical_type(tn->target_expr.get(), tn->type_name_arg, scope, "$typename"));
}

LogicVal ExprEvaluator::eval_typeop(TypeOpNode* ton, const std::string& scope) {
    if (!ton) {
        throw std::runtime_error("[CAS-DTINPCIL] type() requires an argument per IEEE 1800-2023 section 6.23");
    }
    return LogicVal::make_string(resolve_canonical_type(ton->target_expr.get(), ton->type_name_arg, scope, "type()"));
}

LogicVal ExprEvaluator::eval_array_dimension_query(ArrayDimensionQueryNode* node, const std::string& scope) {
    if (!node) {
        throw std::runtime_error("[CAS-DTINPCIL] Array query system function requires exactly one argument per IEEE 1800-2023 section 20.7");
    }

    std::string var_name = "";
    bool is_index_select = false;
    if (!node->type_name_arg.empty()) {
        var_name = node->type_name_arg;
    } else if (auto id = dynamic_cast<IdentifierNode*>(node->target.get())) {
        var_name = id->name;
    } else if (auto ma = dynamic_cast<MemberAccessNode*>(node->target.get())) {
        var_name = ma->var_name + "." + ma->member_name;
    } else if (auto idx = dynamic_cast<IndexSelectNode*>(node->target.get())) {
        var_name = idx->name;
        is_index_select = true;
    }

    VariableDimMetadata meta;
    bool found = false;

    // 1. Check local variables
    if (!var_name.empty() && context.has_active_frame()) {
        LocalVar* loc = context.lookup_local(var_name);
        if (loc && loc->is_vector_or_array && !loc->dimensions.empty()) {
            meta.dimensions = loc->dimensions;
            meta.unpacked_dims = loc->unpacked_dims;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 2. Check call stack
    if (!found && !var_name.empty() && current_bp && !current_bp->call_stack.empty()) {
        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
            LocalVar* loc = it->local_frame.get_var(var_name);
            if (loc && loc->is_vector_or_array && !loc->dimensions.empty()) {
                meta.dimensions = loc->dimensions;
                meta.unpacked_dims = loc->unpacked_dims;
                meta.is_vector_or_array = true;
                found = true;
                break;
            } else if (loc && (loc->value.is_string || loc->type_name == "string")) {
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 0;
                int64_t n = (int64_t)loc->value.str_val.size();
                int64_t r = (n > 0) ? (n - 1) : 0;
                meta.dimensions.push_back({0, r, false, false, false});
                found = true;
                break;
            }
        }
    }

    // 3. Check engine dynamic array
    if (!found && !var_name.empty()) {
        DynamicArrayObject* da = engine.get_dynamic_array(var_name, scope);
        if (da) {
            meta.dimensions.push_back({0, (int64_t)da->size() - 1, true, true, false});
            if (da->elem_width > 1) {
                meta.dimensions.push_back({(int64_t)da->elem_width - 1, 0, false, false, false});
            }
            meta.unpacked_dims = 1;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 4. Check engine queue
    if (!found && !var_name.empty()) {
        QueueObject* q = engine.get_queue(var_name, scope);
        if (q) {
            meta.dimensions.push_back({0, (int64_t)q->size() - 1, true, false, true});
            if (q->elem_width > 1) {
                meta.dimensions.push_back({(int64_t)q->elem_width - 1, 0, false, false, false});
            }
            meta.unpacked_dims = 1;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 5. Check engine memory_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        std::string mem_key = "";
        if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
        else if (engine.memory_map.find(var_name) != engine.memory_map.end()) mem_key = var_name;
        if (!mem_key.empty()) {
            const auto& mem = engine.memory_map.at(mem_key);
            meta.dimensions = mem.dimensions;
            meta.unpacked_dims = mem.unpacked_dims_count;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 6. Check engine.var_dimensions
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
            meta = engine.var_dimensions.at(scoped_var);
            found = true;
        } else if (engine.var_dimensions.find(var_name) != engine.var_dimensions.end()) {
            meta = engine.var_dimensions.at(var_name);
            found = true;
        }
    }

    // 7. Check engine.net_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        size_t nid = (size_t)-1;
        if (engine.net_map.find(scoped_var) != engine.net_map.end()) nid = engine.net_map.at(scoped_var);
        else if (engine.net_map.find(var_name) != engine.net_map.end()) nid = engine.net_map.at(var_name);
        if (nid != (size_t)-1) {
            const auto& net = engine.netlist[nid];
            if (net.value.is_string || net.type_name == "string") {
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 0;
                int64_t n = (int64_t)net.value.str_val.size();
                int64_t r = (n > 0) ? (n - 1) : 0;
                meta.dimensions.push_back({0, r, false, false, false});
                found = true;
            } else if (net.width > 1) {
                meta.dimensions.push_back({(int64_t)net.width - 1, 0, false, false, false});
                meta.unpacked_dims = 0;
                meta.is_vector_or_array = true;
                found = true;
            }
        }
    }

    // 8. Check Parser::find_type_dim_metadata
    if (!found && !var_name.empty()) {
        const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
        if (tmeta && !tmeta->dimensions.empty()) {
            meta = *tmeta;
            found = true;
        }
    }

    // 9. Parse primitive keywords with bracket dimensions (e.g. logic[31:0])
    if (!found && !node->type_name_arg.empty()) {
        std::string s = node->type_name_arg;
        size_t pos = 0;
        while ((pos = s.find('[', pos)) != std::string::npos) {
            size_t cpos = s.find(':', pos);
            size_t epos = s.find(']', pos);
            if (cpos != std::string::npos && epos != std::string::npos && cpos < epos) {
                int64_t left = std::stoll(s.substr(pos + 1, cpos - pos - 1));
                int64_t right = std::stoll(s.substr(cpos + 1, epos - cpos - 1));
                meta.dimensions.push_back({left, right, false, false, false});
                meta.is_vector_or_array = true;
                found = true;
            }
            pos = epos + 1;
        }
    }

    // 10. Check engine.param_val_map and engine.param_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        LogicVal pval;
        bool has_pval = false;
        if (engine.param_val_map.count(scoped_var)) {
            pval = engine.param_val_map.at(scoped_var);
            has_pval = true;
        } else if (engine.param_val_map.count(var_name)) {
            pval = engine.param_val_map.at(var_name);
            has_pval = true;
        } else if (engine.param_map.count(scoped_var)) {
            pval = LogicVal::make_known(32, engine.param_map.at(scoped_var));
            has_pval = true;
        } else if (engine.param_map.count(var_name)) {
            pval = LogicVal::make_known(32, engine.param_map.at(var_name));
            has_pval = true;
        }
        if (has_pval) {
            uint32_t w = pval.width > 0 ? pval.width : 32;
            meta.dimensions.push_back({(int64_t)w - 1, 0, false, false, false});
            meta.unpacked_dims = 0;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    if (found && is_index_select && !meta.dimensions.empty()) {
        meta.dimensions.erase(meta.dimensions.begin());
        if (meta.unpacked_dims > 0) meta.unpacked_dims--;
    }

    if (!found || !meta.is_vector_or_array || meta.dimensions.empty()) {
        throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
    }

    if (node->kind == DimQueryKind::TOTAL_DIMENSIONS) {
        return LogicVal::make_known(32, meta.dimensions.size(), true);
    } else {
        return LogicVal::make_known(32, meta.unpacked_dims, true);
    }
}

LogicVal ExprEvaluator::eval_array_bound_query(ArrayBoundQueryNode* node, const std::string& scope) {
    std::string var_name = node->type_name_arg;
    bool is_index_select = false;
    if (var_name.empty()) {
        if (auto id = dynamic_cast<IdentifierNode*>(node->target.get())) {
            var_name = id->name;
        } else if (auto ma = dynamic_cast<MemberAccessNode*>(node->target.get())) {
            var_name = ma->var_name + "." + ma->member_name;
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(node->target.get())) {
            var_name = idx->name;
            is_index_select = true;
        }
    }

    VariableDimMetadata meta;
    bool found = false;

    // 1. Check local variables in execution context
    if (!var_name.empty() && context.has_active_frame()) {
        LocalVar* loc = context.lookup_local(var_name);
        if (loc) {
            if (loc->is_dynamic_array) {
                meta.is_dynamic = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)loc->dyn_array_data.size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, true, false});
                if (loc->dyn_array_data.elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)loc->dyn_array_data.elem_width - 1, 0, false, false, false});
                }
                found = true;
            } else if (loc->is_queue) {
                meta.is_queue = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)loc->queue_data.size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, false, true});
                if (loc->queue_data.elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)loc->queue_data.elem_width - 1, 0, false, false, false});
                }
                found = true;
            } else if (loc->is_vector_or_array && !loc->dimensions.empty()) {
                meta.dimensions = loc->dimensions;
                meta.unpacked_dims = loc->unpacked_dims;
                meta.is_vector_or_array = true;
                found = true;
            } else if (loc->value.is_string || loc->type_name == "string") {
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 0;
                int64_t n = (int64_t)loc->value.str_val.size();
                int64_t r = (n > 0) ? (n - 1) : 0;
                meta.dimensions.push_back({0, r, false, false, false});
                found = true;
            } else if (loc->width > 1) {
                meta.dimensions.push_back({(int64_t)loc->width - 1, 0, false, false, false});
                meta.unpacked_dims = 0;
                meta.is_vector_or_array = true;
                found = true;
            }
        }
    }

    // 2. Check call stack
    if (!found && !var_name.empty() && current_bp && !current_bp->call_stack.empty()) {
        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
            LocalVar* loc = it->local_frame.get_var(var_name);
            if (loc && loc->is_vector_or_array && !loc->dimensions.empty()) {
                meta.dimensions = loc->dimensions;
                meta.unpacked_dims = loc->unpacked_dims;
                meta.is_vector_or_array = true;
                found = true;
                break;
            } else if (loc && (loc->value.is_string || loc->type_name == "string")) {
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 0;
                int64_t n = (int64_t)loc->value.str_val.size();
                int64_t r = (n > 0) ? (n - 1) : 0;
                meta.dimensions.push_back({0, r, false, false, false});
                found = true;
                break;
            }
        }
    }

    // 3. Check engine dynamic array
    if (!found && !var_name.empty()) {
        DynamicArrayObject* da = engine.get_dynamic_array(var_name, scope);
        if (da) {
            meta.dimensions.push_back({0, (int64_t)da->size() - 1, true, true, false});
            if (da->elem_width > 1) {
                meta.dimensions.push_back({(int64_t)da->elem_width - 1, 0, false, false, false});
            }
            meta.unpacked_dims = 1;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 4. Check engine queue
    if (!found && !var_name.empty()) {
        QueueObject* q = engine.get_queue(var_name, scope);
        if (q) {
            meta.dimensions.push_back({0, (int64_t)q->size() - 1, true, false, true});
            if (q->elem_width > 1) {
                meta.dimensions.push_back({(int64_t)q->elem_width - 1, 0, false, false, false});
            }
            meta.unpacked_dims = 1;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 5. Check engine memory_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        std::string mem_key = "";
        if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
        else if (engine.memory_map.find(var_name) != engine.memory_map.end()) mem_key = var_name;
        if (!mem_key.empty()) {
            const auto& mem = engine.memory_map.at(mem_key);
            meta.dimensions = mem.dimensions;
            meta.unpacked_dims = mem.unpacked_dims_count;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    // 6. Check engine.var_dimensions
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
            meta = engine.var_dimensions.at(scoped_var);
            found = true;
        } else if (engine.var_dimensions.find(var_name) != engine.var_dimensions.end()) {
            meta = engine.var_dimensions.at(var_name);
            found = true;
        }
    }

    // 7. Check engine.net_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        size_t nid = (size_t)-1;
        if (engine.net_map.find(scoped_var) != engine.net_map.end()) nid = engine.net_map.at(scoped_var);
        else if (engine.net_map.find(var_name) != engine.net_map.end()) nid = engine.net_map.at(var_name);
        if (nid != (size_t)-1) {
            const auto& net = engine.netlist[nid];
            if (net.value.is_string || net.type_name == "string") {
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 0;
                int64_t n = (int64_t)net.value.str_val.size();
                int64_t r = (n > 0) ? (n - 1) : 0;
                meta.dimensions.push_back({0, r, false, false, false});
                found = true;
            } else if (net.width > 1) {
                meta.dimensions.push_back({(int64_t)net.width - 1, 0, false, false, false});
                meta.unpacked_dims = 0;
                meta.is_vector_or_array = true;
                found = true;
            }
        }
    }

    // 8. Check Parser::find_type_dim_metadata
    if (!found && !var_name.empty()) {
        const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
        if (tmeta && !tmeta->dimensions.empty()) {
            meta = *tmeta;
            found = true;
        }
    }

    // 9. Parse primitive keywords with bracket dimensions (e.g. logic[31:0])
    if (!found && !node->type_name_arg.empty()) {
        std::string s = node->type_name_arg;
        size_t pos = 0;
        while ((pos = s.find('[', pos)) != std::string::npos) {
            size_t cpos = s.find(':', pos);
            size_t epos = s.find(']', pos);
            if (cpos != std::string::npos && epos != std::string::npos && cpos < epos) {
                int64_t left = std::stoll(s.substr(pos + 1, cpos - pos - 1));
                int64_t right = std::stoll(s.substr(cpos + 1, epos - cpos - 1));
                meta.dimensions.push_back({left, right, false, false, false});
                meta.is_vector_or_array = true;
                found = true;
            }
            pos = epos + 1;
        }
    }

    // 10. Check engine.param_val_map and engine.param_map
    if (!found && !var_name.empty()) {
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        LogicVal pval;
        bool has_pval = false;
        if (engine.param_val_map.count(scoped_var)) {
            pval = engine.param_val_map.at(scoped_var);
            has_pval = true;
        } else if (engine.param_val_map.count(var_name)) {
            pval = engine.param_val_map.at(var_name);
            has_pval = true;
        } else if (engine.param_map.count(scoped_var)) {
            pval = LogicVal::make_known(32, engine.param_map.at(scoped_var));
            has_pval = true;
        } else if (engine.param_map.count(var_name)) {
            pval = LogicVal::make_known(32, engine.param_map.at(var_name));
            has_pval = true;
        }
        if (has_pval) {
            uint32_t w = pval.width > 0 ? pval.width : 32;
            meta.dimensions.push_back({(int64_t)w - 1, 0, false, false, false});
            meta.unpacked_dims = 0;
            meta.is_vector_or_array = true;
            found = true;
        }
    }

    if (found && is_index_select && !meta.dimensions.empty()) {
        meta.dimensions.erase(meta.dimensions.begin());
        if (meta.unpacked_dims > 0) meta.unpacked_dims--;
    }

    if (!found || !meta.is_vector_or_array || meta.dimensions.empty()) {
        throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
    }

    int64_t dim = 1;
    if (node->dimension_expr) {
        LogicVal dval = eval(node->dimension_expr.get(), scope);
        dim = (int64_t)dval.to_signed();
    }

    if (dim < 1 || (size_t)dim > meta.dimensions.size()) {
        throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 20.7");
    }

    const auto& d = meta.dimensions[dim - 1];
    switch (node->kind) {
        case BoundQueryKind::LEFT:
            return LogicVal::make_known(32, (uint64_t)(int64_t)d.left, true);
        case BoundQueryKind::RIGHT:
            return LogicVal::make_known(32, (uint64_t)(int64_t)d.right, true);
        case BoundQueryKind::LOW:
            return LogicVal::make_known(32, (uint64_t)(int64_t)d.low(), true);
        case BoundQueryKind::HIGH:
            return LogicVal::make_known(32, (uint64_t)(int64_t)d.high(), true);
        case BoundQueryKind::INCREMENT: {
            int64_t inc = d.increment();
            uint64_t val = (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
            return LogicVal::make_known(32, val, true);
        }
    }
    return LogicVal::make_x(32);
}

