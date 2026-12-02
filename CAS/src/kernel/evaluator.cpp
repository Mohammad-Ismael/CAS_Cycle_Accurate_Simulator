#include "../../include/kernel/evaluator.hpp"
#include "../../include/engine.hpp"
#include "../../include/kernel/logic_ops.hpp"
#include "../../include/frontend/parser.hpp"
#include "../../include/kernel/trace_buffer.hpp"
#include "../../include/kernel/vpi_runtime.hpp"
#include <iostream>
#include <iomanip>
#include <cstdio>
#include <unordered_set>
#include <cmath>

static inline uint64_t scale_delay_ticks(uint64_t raw_d, const BoundProcess& bp) {
    if (raw_d == 0) return 0;
    return (bp.cached_delay_scale > 0.0)
        ? (uint64_t)std::llround((double)raw_d * bp.cached_delay_scale)
        : raw_d;
}

void Evaluator::report_rt_violation(const std::string& file, int line, const char* msg) {
    std::string formatted = "\"" + file + "\", " + std::to_string(line) + ": " + msg + "\n";
    uint32_t pid = engine.scheduler.current_running_comb_proc;
    if (pid != UINT32_MAX) {
        engine.scheduler.pending_comb_rt_violations[pid].push_back(std::move(formatted));
    } else {
        std::cerr << formatted;
    }
}

static std::string format_real_with_spec(double d, bool pad_zero, int width, int precision, char spec) {
    char buf[128];
    char fmt_spec[32];
    if (width > 0 && precision >= 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d.%d%c", pad_zero ? "0" : "", width, precision, spec);
    } else if (precision >= 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%.%d%c", precision, spec);
    } else if (width > 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d%c", pad_zero ? "0" : "", width, spec);
    } else {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%c", spec);
    }
    std::snprintf(buf, sizeof(buf), fmt_spec, d);
    return std::string(buf);
}
#include <functional>
#include <queue>

static LogicVal extend_unsized_literal_if_needed(const ExpressionNode* expr, LogicVal val, uint32_t target_width) {
    if (target_width <= val.width) return val;
    if (auto num = dynamic_cast<const NumberNode*>(expr)) {
        if ((num->is_unbased || !num->explicit_size) && num->width > 0) {
            bool msb_b = (num->bval >> (num->width - 1)) & 1;
            if (num->is_unbased || msb_b) {
                bool msb_a = (num->aval >> (num->width - 1)) & 1;
                LogicVal res(target_width, 0, 0, val.is_signed);
                res.deposit_slice(0, val.width, val);
                for (uint32_t i = val.width; i < target_width; ++i) {
                    res.set_bit(i, msb_a, msb_b);
                }
                res.mask();
                return res;
            }
        }
    }
    return val;
}

Evaluator::Evaluator(Engine& eng) 
    : engine(eng), expr_eval(eng), current_bp(nullptr) {}

void Evaluator::set_current_process(BoundProcess* bp) {
    current_bp = bp;
    expr_eval.set_current_process(bp);
}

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

void Evaluator::execute_fast_assignments(BoundProcess& bp) {
    for (const auto& fa : bp.fast_assignments) {
        uint32_t dst = fa.dst_net_id;
        uint32_t src = fa.src_net_id;
        if (dst >= engine.netlist.size() || src >= engine.netlist.size()) continue;
        if (engine.netlist[dst].has_procedural_assign) continue;

        const auto& s_val = engine.netlist[src].value;
        LogicVal casted = (engine.netlist[dst].type_name == "string")
            ? s_val
            : (engine.netlist[dst].width == engine.netlist[src].width && engine.netlist[dst].is_signed == engine.netlist[src].is_signed)
                ? s_val
                : LogicOps::cast_width(s_val, engine.netlist[dst].width, engine.netlist[dst].is_signed);

        if (fa.is_nba) {
            engine.scheduler.queue_nba(dst, casted);
        } else {
            LogicVal old_v = engine.netlist[dst].value;
            engine.netlist[dst].set(casted);
            if (dst < engine.scheduler.native_nets_u64.size()) {
                engine.scheduler.native_nets_u64[dst] = casted.aval;
            }
            if (dst < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[dst]) {
                    if (other_id != dst && other_id < engine.netlist.size()) {
                        engine.netlist[other_id].set(casted);
                        if (other_id < engine.scheduler.native_nets_u64.size()) {
                            engine.scheduler.native_nets_u64[other_id] = casted.aval;
                        }
                    }
                }
            }
            if (engine.netlist[dst].value != old_v) {
                engine.scheduler.notify_net_changed(dst, &old_v);
            }
        }
    }
}

LogicVal Evaluator::eval_expr(ExpressionNode* expr, const std::string& scope) {
    return expr_eval.eval(expr, scope);
}

LogicVal Evaluator::eval_gate(const GateInstance& g) {
    if (g.type == GateType::UDP) {
        auto it = Parser::global_udp_defs.find(g.udp_name);
        if (it == Parser::global_udp_defs.end()) {
            return LogicVal::make_x(1);
        }
        const auto& udp = it->second;
        std::vector<char> actual_inputs;
        for (auto* expr : g.in_exprs) {
            LogicVal v = eval_expr(expr, g.scope);
            char c = 'x';
            if ((v.bval & 1) != 0) {
                c = 'x';
            } else if ((v.aval & 1) != 0) {
                c = '1';
            } else {
                c = '0';
            }
            actual_inputs.push_back(c);
        }

        for (const auto& row : udp->table) {
            if (row.inputs.size() != actual_inputs.size()) continue;
            bool match = true;
            for (size_t i = 0; i < actual_inputs.size(); ++i) {
                char row_sym = row.inputs[i];
                char act_sym = actual_inputs[i];
                if (row_sym == '?') {
                    continue;
                }
                if (row_sym == 'b' || row_sym == 'B') {
                    if (act_sym == '0' || act_sym == '1') continue;
                    match = false;
                    break;
                }
                if (row_sym == act_sym) {
                    continue;
                }
                match = false;
                break;
            }
            if (match) {
                if (row.output == '1') return LogicVal(1, 1, 0);
                if (row.output == '0') return LogicVal(1, 0, 0);
                if (row.output == '-') {
                    return read_slice(g.out_target);
                }
                return LogicVal(1, 1, 1);
            }
        }
        return LogicVal(1, 1, 1);
    }

    if (g.type == GateType::BUFIF0 || g.type == GateType::BUFIF1 ||
        g.type == GateType::NOTIF0 || g.type == GateType::NOTIF1) {
        LogicVal data_val = (g.in_exprs.size() > 0) ? eval_expr(g.in_exprs[0], g.scope) : LogicVal::make_x(1);
        LogicVal ctrl_val = (g.in_exprs.size() > 1) ? eval_expr(g.in_exprs[1], g.scope) : LogicVal::make_x(1);
        bool if1 = (g.type == GateType::BUFIF1 || g.type == GateType::NOTIF1);
        bool inv = (g.type == GateType::NOTIF0 || g.type == GateType::NOTIF1);
        return LogicOps::eval_bufif(if1, inv, data_val, ctrl_val);
    }

    if (g.type == GateType::BUF) {
        return (g.in_exprs.size() > 0) ? eval_expr(g.in_exprs[0], g.scope) : LogicVal::make_x(1);
    }
    if (g.type == GateType::NOT) {
        LogicVal in0 = (g.in_exprs.size() > 0) ? eval_expr(g.in_exprs[0], g.scope) : LogicVal::make_x(1);
        return LogicOps::bitwise_not(in0);
    }

    if (g.in_exprs.empty()) return LogicVal::make_x(1);
    LogicVal res = eval_expr(g.in_exprs[0], g.scope);
    for (size_t i = 1; i < g.in_exprs.size(); ++i) {
        LogicVal next_in = eval_expr(g.in_exprs[i], g.scope);
        if (g.type == GateType::AND || g.type == GateType::NAND) res = LogicOps::bitwise_and(res, next_in);
        else if (g.type == GateType::OR || g.type == GateType::NOR) res = LogicOps::bitwise_or(res, next_in);
        else if (g.type == GateType::XOR || g.type == GateType::XNOR) res = LogicOps::bitwise_xor(res, next_in);
    }
    if (g.type == GateType::NAND || g.type == GateType::NOR || g.type == GateType::XNOR) {
        res = LogicOps::bitwise_not(res);
    }
    return res;
}

static void print_default_dec(const LogicVal& val) {
    std::string s;
    int def_w = 1;
    if (val.is_signed) {
        s = std::to_string(val.to_signed());
        if (val.width <= 8) def_w = 5;
        else if (val.width <= 16) def_w = 7;
        else if (val.width <= 32) def_w = 14;
        else def_w = 22;
    } else {
        if (val.width <= 64) s = std::to_string(val.aval);
        else s = val.to_dec_string();
        if (val.width == 1) def_w = 1;
        else if (val.width <= 4) def_w = 2;
        else if (val.width <= 32) def_w = 10;
        else def_w = (int)std::ceil(val.width * 0.30103);
    }
    int pad = def_w - (int)s.size();
    if (pad > 0) std::cout << std::string(pad, ' ');
    std::cout << s;
}

void Evaluator::check_monitor() {
    if (!engine.monitor_session.active) return;
    set_current_process(nullptr);
    expr_eval.set_current_process(nullptr);

    bool values_changed = false;
    std::vector<LogicVal> current_values;

    for (const auto& expr : engine.monitor_session.arg_exprs) {
        if (!expr) {
            current_values.push_back(LogicVal::make_x(1));
            continue;
        }
        current_values.push_back(eval_expr(expr.get(), engine.monitor_session.scope));
    }

    if (engine.monitor_session.prev_values.empty()) {
        values_changed = true;
    } else {
        // IEEE 1800-2023 §21.2.2: Only watched signals trigger $monitor, NOT $time
        for (size_t i = 0; i < current_values.size(); ++i) {
            if (i < engine.monitor_session.arg_exprs.size()) {
                if (auto id = dynamic_cast<IdentifierNode*>(engine.monitor_session.arg_exprs[i].get())) {
                    if (id->name == "$time") continue;
                }
            }
            if (current_values[i] != engine.monitor_session.prev_values[i]) {
                values_changed = true;
                break;
            }
        }
    }

    if (values_changed) {
        engine.monitor_session.prev_values = current_values;

        if (!engine.is_monitor_allowed()) return;

        engine.record_display_location("$monitor", engine.monitor_session.src_file, engine.monitor_session.src_line);
        if (!engine.monitor_session.src_file.empty() && engine.monitor_session.src_line > 0) {
            std::cout << "[CAS $monitor " << engine.monitor_session.src_file << ":" << engine.monitor_session.src_line << "] ";
        } else {
            std::cout << "[CAS $monitor] ";
        }

        if (engine.monitor_session.has_leading_time) {
            std::cout << engine.get_sim_time() << " ";
        }

        if (engine.monitor_session.format_string.empty()) {
            for (size_t i = 0; i < current_values.size(); ++i) {
                const auto& val = current_values[i];
                if (val.is_string) {
                    std::cout << val.str_val;
                } else if (val.is_real) {
                    if (engine.monitor_session.default_radix == 'd') std::cout << (int64_t)std::llround(val.real_val);
                    else std::cout << val.real_val;
                } else if (val.is_unknown() && engine.monitor_session.default_radix == 'd') {
                    if (val.width <= 64 && val.aval == 0 && val.bval != 0) std::cout << "z";
                    else std::cout << "x";
                } else if (engine.monitor_session.default_radix == 'b') {
                    std::cout << val.to_bin_string();
                } else if (engine.monitor_session.default_radix == 'o') {
                    std::cout << val.to_oct_string();
                } else if (engine.monitor_session.default_radix == 'h' || engine.monitor_session.default_radix == 'x') {
                    std::cout << val.to_hex_string(true);
                } else { // 'd'
                    print_default_dec(val);
                }
            }
            std::cout << "\n";
            return;
        }

        size_t arg_idx = 0;
        size_t fmt_len = engine.monitor_session.format_string.size();
        for (size_t i = 0; i < fmt_len; ++i) {
            if (engine.monitor_session.format_string[i] == '%' && i + 1 < fmt_len) {
                ++i;
                if (engine.monitor_session.format_string[i] == '%') {
                    std::cout << '%';
                    continue;
                }
                bool pad_zero = false;
                int width = 0;
                if (engine.monitor_session.format_string[i] == '0') {
                    pad_zero = true;
                    ++i;
                }
                while (i < fmt_len && std::isdigit((unsigned char)engine.monitor_session.format_string[i])) {
                    width = width * 10 + (engine.monitor_session.format_string[i] - '0');
                    ++i;
                }
                int precision = -1;
                if (i < fmt_len && engine.monitor_session.format_string[i] == '.') {
                    ++i;
                    precision = 0;
                    while (i < fmt_len && std::isdigit((unsigned char)engine.monitor_session.format_string[i])) {
                        precision = precision * 10 + (engine.monitor_session.format_string[i] - '0');
                        ++i;
                    }
                }
                char spec = (i < fmt_len) ? engine.monitor_session.format_string[i] : ' ';

                if (arg_idx < current_values.size()) {
                    const auto& val = current_values[arg_idx++];
                    if (spec == 's') {
                        std::cout << val.to_ascii_string();
                    } else if (val.is_unknown() && (spec == 'd' || spec == 't')) {
                        std::cout << "x";
                    } else {
                        if (spec == 'd' || spec == 't') {
                            if (val.is_real) {
                                std::cout << (int64_t)std::llround(val.real_val);
                            } else if (val.is_signed) {
                                std::cout << val.to_signed();
                            } else {
                                if (val.width <= 64) std::cout << val.aval;
                                else std::cout << val.to_dec_string();
                            }
                        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                            std::cout << format_real_with_spec(val.to_real(), pad_zero, width, precision, spec);
                        } else if (spec == 'b') {
                            std::cout << val.to_bin_string();
                        } else if (spec == 'o') {
                            std::cout << val.to_oct_string();
                        } else if (spec == 'h' || spec == 'x' || spec == 'H' || spec == 'X') {
                            std::string hx = val.to_hex_string(true);
                            if (spec == 'H' || spec == 'X') {
                                for (char& c : hx) c = (char)std::toupper((unsigned char)c);
                            }
                            if (pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = "0" + hx;
                            } else if (!pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = " " + hx;
                            } else if (!pad_zero && width == 0) {
                                size_t hex_digits = (val.width + 3) / 4;
                                while (hx.size() < hex_digits) hx = "0" + hx;
                            }
                            std::cout << hx;
                        } else {
                            if (val.width <= 64) std::cout << val.aval;
                            else std::cout << val.to_dec_string();
                        }
                    }
                }
            } else {
                std::cout << engine.monitor_session.format_string[i];
            }
        }
        while (arg_idx < current_values.size()) {
            const auto& val = current_values[arg_idx++];
            if (val.is_string) {
                std::cout << val.str_val;
            } else if (val.is_real) {
                if (engine.monitor_session.default_radix == 'd') std::cout << (int64_t)std::llround(val.real_val);
                else std::cout << val.real_val;
            } else if (val.is_unknown() && engine.monitor_session.default_radix == 'd') {
                if (val.width <= 64 && val.aval == 0 && val.bval != 0) std::cout << "z";
                else std::cout << "x";
            } else if (engine.monitor_session.default_radix == 'b') {
                std::cout << val.to_bin_string();
            } else if (engine.monitor_session.default_radix == 'o') {
                std::cout << val.to_oct_string();
            } else if (engine.monitor_session.default_radix == 'h' || engine.monitor_session.default_radix == 'x') {
                std::cout << val.to_hex_string(true);
            } else { // 'd'
                print_default_dec(val);
            }
        }
        std::cout << "\n";
    }
}

bool Evaluator::has_returned(const BoundProcess& bp) const {
    if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().current_frame()->returned) {
        return true;
    }
    if (!bp.call_stack.empty() && bp.call_stack.back().returned) {
        return true;
    }
    return false;
}

void Evaluator::execute_randsequence(RandSequenceStatementNode* rseq, BoundProcess& bp) {
    if (!rseq || rseq->rules.empty()) return;

    std::unordered_map<std::string, const RandSeqRule*> rule_map;
    for (const auto& r : rseq->rules) {
        rule_map[r.name] = &r;
    }

    std::string start_prod = rseq->top_production.empty() ? rseq->rules[0].name : rseq->top_production;
    if (rule_map.find(start_prod) == rule_map.end()) {
        throw std::runtime_error("[CAS-RANDSEQ] Undefined starting production in randsequence: '" + start_prod + "'");
    }

    bool rseq_break = false;
    bool rseq_return = false;

    auto execute_action_block = [&](const std::vector<std::unique_ptr<StatementNode>>& stmts) {
        for (const auto& s : stmts) {
            if (rseq_break || rseq_return) break;
            if (!engine.scheduler.is_active()) break;

            execute_statement(s.get(), bp);

            if (bp.loop_break) {
                bp.loop_break = false;
                rseq_break = true;
                break;
            }
            if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().current_frame()->returned) {
                expr_eval.get_context().current_frame()->returned = false;
                rseq_return = true;
                break;
            }
            if (!bp.call_stack.empty() && bp.call_stack.back().returned) {
                bp.call_stack.back().returned = false;
                rseq_return = true;
                break;
            }
        }
    };

    std::function<void(const std::string&, const std::vector<LogicVal>&)> eval_prod;

    auto eval_item = [&](const RandSeqProdItem& item) {
        if (rseq_break || rseq_return) return;
        if (item.is_action_block) {
            execute_action_block(item.action_stmts);
        } else {
            std::vector<LogicVal> arg_vals;
            for (const auto& a : item.args) {
                arg_vals.push_back(a ? eval_expr(a.get(), bp.scope) : LogicVal::make_x(32));
            }
            eval_prod(item.prod_name, arg_vals);
        }
    };

    eval_prod = [&](const std::string& prod_name, const std::vector<LogicVal>& actual_args) {
        if (rseq_break) return;
        auto it = rule_map.find(prod_name);
        if (it == rule_map.end()) {
            throw std::runtime_error("[CAS-RANDSEQ] Undefined production in randsequence: '" + prod_name + "'");
        }
        const RandSeqRule* rule = it->second;

        bool has_frame = !rule->formals.empty();
        if (has_frame) {
            std::string frame_name = "randsequence__" + rule->name;
            expr_eval.get_context().push_frame(frame_name);
            for (size_t i = 0; i < rule->formals.size(); ++i) {
                const auto& formal = rule->formals[i];
                expr_eval.get_context().declare_local(formal.second, 32, true, formal.first);
                if (i < actual_args.size()) {
                    expr_eval.get_context().set_local_value(formal.second, actual_args[i]);
                }
            }
        }

        if (rule->kind == RandSeqRuleKind::IF_ELSE) {
            LogicVal c = eval_expr(rule->if_cond.get(), bp.scope);
            if (c.to_bool()) {
                for (const auto& item : rule->then_items) {
                    if (rseq_break || rseq_return) break;
                    eval_item(item);
                }
            } else {
                for (const auto& item : rule->else_items) {
                    if (rseq_break || rseq_return) break;
                    eval_item(item);
                }
            }
        } else if (rule->kind == RandSeqRuleKind::CASE) {
            LogicVal cval = eval_expr(rule->case_expr.get(), bp.scope);
            const RandSeqCaseItem* matched = nullptr;
            const RandSeqCaseItem* def_item = nullptr;

            for (const auto& ci : rule->case_items) {
                if (ci.is_default) {
                    def_item = &ci;
                    continue;
                }
                for (const auto& ce : ci.exprs) {
                    LogicVal arm_val = eval_expr(ce.get(), bp.scope);
                    if (cval == arm_val) {
                        matched = &ci;
                        break;
                    }
                }
                if (matched) break;
            }
            if (!matched) matched = def_item;
            if (matched) {
                for (const auto& item : matched->items) {
                    if (rseq_break || rseq_return) break;
                    eval_item(item);
                }
            }
        } else if (rule->kind == RandSeqRuleKind::REPEAT) {
            LogicVal cnt_val = eval_expr(rule->repeat_count.get(), bp.scope);
            int64_t n = cnt_val.is_unknown() ? 0 : cnt_val.to_signed();
            for (int64_t i = 0; i < n; ++i) {
                if (rseq_break || rseq_return) break;
                for (const auto& item : rule->repeat_items) {
                    if (rseq_break || rseq_return) break;
                    eval_item(item);
                }
            }
        } else {
            int64_t total_weight = 0;
            std::vector<std::pair<int64_t, const RandSeqBranch*>> val_brs;

            for (const auto& b : rule->branches) {
                int64_t w = 1;
                if (b.weight) {
                    LogicVal wv = eval_expr(b.weight.get(), bp.scope);
                    w = wv.is_unknown() ? 0 : wv.to_signed();
                }
                if (w > 0) {
                    total_weight += w;
                    val_brs.push_back({w, &b});
                }
            }

            if (total_weight > 0 && !val_brs.empty()) {
                std::uniform_int_distribution<int64_t> dist(0, total_weight - 1);
                int64_t roll = dist(engine.rng);
                int64_t cum = 0;
                const RandSeqBranch* sel = val_brs[0].second;
                for (const auto& vb : val_brs) {
                    cum += vb.first;
                    if (roll < cum) {
                        sel = vb.second;
                        break;
                    }
                }

                if (sel->is_rand_join && sel->items.size() >= 2) {
                    double prob = 0.5;
                    if (sel->rand_join_prob) {
                        LogicVal pv = eval_expr(sel->rand_join_prob.get(), bp.scope);
                        if (pv.is_real) prob = pv.real_val;
                        else if (!pv.is_unknown()) prob = (double)pv.aval;
                    }
                    std::uniform_real_distribution<double> rdist(0.0, 1.0);
                    bool first_first = (rdist(engine.rng) < prob);
                    if (first_first) {
                        eval_item(sel->items[0]);
                        if (!rseq_break && !rseq_return) eval_item(sel->items[1]);
                    } else {
                        eval_item(sel->items[1]);
                        if (!rseq_break && !rseq_return) eval_item(sel->items[0]);
                    }
                } else {
                    for (const auto& item : sel->items) {
                        if (rseq_break || rseq_return) break;
                        eval_item(item);
                    }
                }
            }
        }

        if (has_frame) {
            expr_eval.get_context().pop_frame();
        }

        if (rseq_return) {
            rseq_return = false;
        }
    };

    eval_prod(start_prod, {});
}

void Evaluator::execute_statement(StatementNode* stmt, BoundProcess& bp) {
    if (!stmt) return;
    set_current_process(&bp);

    if (has_returned(bp) || bp.loop_break || bp.loop_continue) {
        return;
    }

    if (dynamic_cast<LetStatementNode*>(stmt)) {
        return;
    }

    if (dynamic_cast<BreakStatementNode*>(stmt)) {
        bp.loop_break = true;
        return;
    }

    if (dynamic_cast<ContinueStatementNode*>(stmt)) {
        bp.loop_continue = true;
        return;
    }

    if (auto ds = dynamic_cast<DisableStatementNode*>(stmt)) {
        bp.disabled_block = ds->target;
        for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
            auto& proc = engine.processes[pid];
            if (proc.completed) continue;
            bool match_task = false;
            for (const auto& frame : proc.call_stack) {
                if (frame.task_name == ds->target ||
                    (frame.task_name.size() > ds->target.size() &&
                     frame.task_name.substr(frame.task_name.size() - ds->target.size() - 1) == "." + ds->target)) {
                    match_task = true;
                    break;
                }
            }
            if (!match_task) {
                for (auto* s : proc.dynamic_statements) {
                    if (auto tc = dynamic_cast<TaskCallNode*>(s)) {
                        if (tc->task_name == ds->target ||
                            (tc->task_name.size() > ds->target.size() &&
                             tc->task_name.substr(tc->task_name.size() - ds->target.size() - 1) == "." + ds->target)) {
                            match_task = true;
                            break;
                        }
                    }
                }
            }
            if (!match_task) {
                for (const auto& nb : proc.named_blocks) {
                    if (nb == ds->target ||
                        (nb.size() > ds->target.size() &&
                         nb.substr(nb.size() - ds->target.size() - 1) == "." + ds->target) ||
                        (ds->target.size() > nb.size() &&
                         ds->target.substr(ds->target.size() - nb.size() - 1) == "." + nb)) {
                        match_task = true;
                        break;
                    }
                }
            }
            if (!match_task && proc.proc) {
                for (auto& s : proc.proc->body) {
                    if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                        if (blk->name == ds->target ||
                            (blk->name.size() > ds->target.size() &&
                             blk->name.substr(blk->name.size() - ds->target.size() - 1) == "." + ds->target) ||
                            (ds->target.size() > blk->name.size() &&
                             ds->target.substr(ds->target.size() - blk->name.size() - 1) == "." + blk->name)) {
                            match_task = true;
                            break;
                        }
                    }
                }
            }
            if (match_task && pid != bp.pid) {
                proc.completed = true;
                proc.is_delayed = false;
                proc.wait_target.active = false;
                proc.call_stack.clear();
                proc.dynamic_statements.clear();
                proc.is_looping = false;
                engine.scheduler.notify_parent_child_completed(proc.pid);
            }
        }
        return;
    }

    if (auto ret_node = dynamic_cast<ReturnStatementNode*>(stmt)) {
        LogicVal ret_val;
        bool has_expr = (ret_node->expr != nullptr);
        if (has_expr) {
            ret_val = eval_expr(ret_node->expr.get(), bp.scope);
        }
        if (expr_eval.get_context().has_active_frame()) {
            expr_eval.get_context().propagate_return(has_expr, ret_val);
        }
        if (!bp.call_stack.empty()) {
            bp.call_stack.back().returned = true;
            bp.call_stack.back().pc = bp.call_stack.back().flattened_body.size();
        }
        return;
    }
    if (auto imp_stmt = dynamic_cast<ImportStatementNode*>(stmt)) {
        for (const auto& imp : imp_stmt->imports) {
            if (imp.second == "*") {
                bp.active_wildcard_imports.push_back(imp.first);
            } else {
                bp.active_explicit_imports[imp.second] = imp;
            }
        }
        return;
    }

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        auto saved_wc = bp.active_wildcard_imports;
        auto saved_exp = bp.active_explicit_imports;
        for (auto& s : blk->statements) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
            execute_statement(s.get(), bp);
            if (!bp.disabled_block.empty()) {
                if (bp.disabled_block == blk->name || 
                    (!blk->name.empty() && blk->name.size() > bp.disabled_block.size() &&
                     blk->name.substr(blk->name.size() - bp.disabled_block.size() - 1) == "." + bp.disabled_block)) {
                    bp.disabled_block.clear();
                    bp.active_wildcard_imports = std::move(saved_wc);
                    bp.active_explicit_imports = std::move(saved_exp);
                    return;
                }
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return;
            }
            if (has_returned(bp) || bp.loop_break || bp.loop_continue) {
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return;
            }
            if (!engine.scheduler.is_active()) {
                bp.active_wildcard_imports = std::move(saved_wc);
                bp.active_explicit_imports = std::move(saved_exp);
                return;
            }
        }
        bp.active_wildcard_imports = std::move(saved_wc);
        bp.active_explicit_imports = std::move(saved_exp);
        if (!bp.disabled_block.empty()) {
            if (bp.disabled_block == blk->name || 
                (!blk->name.empty() && blk->name.size() > bp.disabled_block.size() &&
                 blk->name.substr(blk->name.size() - bp.disabled_block.size() - 1) == "." + bp.disabled_block)) {
                bp.disabled_block.clear();
            }
        }
        return;
    }

    if (auto vdecl = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        // Resolve width for type parameters, typedefs, enums, and structs in procedural declarations
        auto resolve_vdecl_width = [&](bool is_cl) -> uint32_t {
            if (is_cl) return 64;
            uint32_t eff_w = vdecl->width;
            if (vdecl->type_name.empty()) return eff_w;
            if (const PackedStructType* st = expr_eval.find_struct_type(vdecl->type_name, bp.scope)) {
                if (st->total_width > 0) return st->total_width;
            }
            std::string cur_s = bp.scope;
            while (true) {
                std::string cand = cur_s.empty() ? vdecl->type_name : (cur_s + "." + vdecl->type_name);
                auto it_si = engine.simple_types.find(cand);
                if (it_si != engine.simple_types.end() && it_si->second.width > 0) return it_si->second.width;
                auto it_et = engine.enum_types.find(cand);
                if (it_et != engine.enum_types.end() && it_et->second.width > 0) return it_et->second.width;
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
            }
            auto colon = vdecl->type_name.find("::");
            if (colon != std::string::npos) {
                std::string pkg = vdecl->type_name.substr(0, colon);
                std::string typ = vdecl->type_name.substr(colon + 2);
                auto pit = engine.package_defs.find(pkg);
                if (pit != engine.package_defs.end()) {
                    if (pit->second->simple_typedefs.count(typ) && pit->second->simple_typedefs.at(typ).width > 0)
                        return pit->second->simple_typedefs.at(typ).width;
                }
            } else {
                for (const auto& pkg_pair : engine.package_defs) {
                    if (pkg_pair.second->simple_typedefs.count(vdecl->type_name) && pkg_pair.second->simple_typedefs.at(vdecl->type_name).width > 0)
                        return pkg_pair.second->simple_typedefs.at(vdecl->type_name).width;
                }
            }
            if (engine.enum_types.count(vdecl->type_name) && engine.enum_types.at(vdecl->type_name).width > 0)
                return engine.enum_types.at(vdecl->type_name).width;
            return eff_w;
        };
        if (!bp.call_stack.empty()) {
            auto& cur_frame = bp.call_stack.back();
            if (!cur_frame.local_frame.has_var(vdecl->var_name)) {
                bool is_cl = vdecl->is_class_handle || engine.is_class(vdecl->type_name);
                uint32_t eff_w = resolve_vdecl_width(is_cl);
                cur_frame.local_frame.declare_var(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name, vdecl->is_queue, vdecl->is_dynamic_array, vdecl->is_associative_array, vdecl->assoc_key_type, vdecl->assoc_key_width);
                LocalVar* callee_lv = cur_frame.local_frame.get_var(vdecl->var_name);
                if (callee_lv && is_cl) {
                    callee_lv->is_class_handle = true;
                    callee_lv->class_type_name = !vdecl->class_type_name.empty() ? vdecl->class_type_name : vdecl->type_name;
                    callee_lv->width = 64;
                }
            }
        }
        if (expr_eval.get_context().has_active_frame()) {
            std::string static_key = "";
            bool already_init = false;
            if (vdecl->is_static) {
                std::string scope_id = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->scope_name : bp.scope;
                static_key = scope_id + "::" + vdecl->var_name;
                if (engine.initialized_procedural_static_vars.find(static_key) != engine.initialized_procedural_static_vars.end()) {
                    already_init = true;
                }
            }
            uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
            if (!vdecl->packed_dimensions.empty()) {
                uint32_t tot_w = 0;
                for (const auto& pd : vdecl->packed_dimensions) {
                    if (pd.left_expr && pd.right_expr) {
                        LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                        LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                        int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                        int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                        uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                        tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                    }
                }
                if (tot_w > 0) eff_w = tot_w;
            }
            expr_eval.get_context().declare_local(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name);
            LocalVar* lv = expr_eval.get_context().lookup_local(vdecl->var_name);
            if (lv) {
                if (vdecl->is_static) {
                    lv->is_static = true;
                    lv->static_key = static_key;
                    if (already_init) {
                        lv->value = engine.procedural_static_vars[static_key];
                        return;
                    }
                }
                if (vdecl->is_queue) {
                    lv->is_queue = true;
                    lv->queue_data = QueueObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
                }
                if (vdecl->is_dynamic_array) {
                    lv->is_dynamic_array = true;
                    lv->dyn_array_data = DynamicArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
                }
                if (vdecl->is_associative_array) {
                    lv->is_associative_array = true;
                    bool is_2st = (vdecl->type_name == "bit" || vdecl->type_name == "int" || vdecl->type_name == "byte" || vdecl->type_name == "shortint" || vdecl->type_name == "longint");
                    lv->assoc_array_data = AssociativeArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed, vdecl->assoc_key_type, vdecl->assoc_key_width, is_2st);
                    if (vdecl->init_expr) {
                        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get())) {
                            for (const auto& elem : ucat->elements) {
                                if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                    if (pm->member_name == "default") {
                                        lv->assoc_array_data.has_default_val = true;
                                        lv->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                    }
                                }
                            }
                        }
                    }
                }
                if (vdecl->is_unpacked_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->elem_width;
                    lv->array_size = vdecl->array_size;
                    lv->arr_start_idx = vdecl->arr_start_idx;
                    lv->arr_end_idx = vdecl->arr_end_idx;
                    lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
                }
                if (vdecl->is_class_handle) {
                    lv->is_class_handle = true;
                    lv->class_type_name = vdecl->class_type_name;
                    lv->value = LogicVal(64, 0, 0);
                    lv->width = 64;
                }
                if (!vdecl->unpacked_dimensions.empty()) {
                    for (const auto& udim : vdecl->unpacked_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                        if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                        if (udim.is_single) {
                            b2 = b1 > 0 ? (b1 - 1) : 0;
                            b1 = 0;
                        }
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = true;
                        lv->dimensions.push_back(info);
                    }
                    lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
                    if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                        lv->is_unpacked_array = true;
                        lv->elem_width = vdecl->width;
                        uint32_t tot = 1;
                        for (const auto& d : lv->dimensions) {
                            if (d.is_unpacked) tot *= (uint32_t)d.size();
                        }
                        lv->array_size = tot;
                        lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                        lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                        lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                    }
                }
                if (!vdecl->packed_dimensions.empty()) {
                    for (const auto& pdim : vdecl->packed_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                        if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = false;
                        lv->dimensions.push_back(info);
                    }
                    lv->is_vector_or_array = true;
                } else if (!vdecl->type_name.empty()) {
                    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                    if (tmeta) {
                        for (const auto& d : tmeta->dimensions) {
                            if (d.is_unpacked) {
                                lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                                lv->unpacked_dims++;
                            } else {
                                lv->dimensions.push_back(d);
                            }
                        }
                        lv->is_vector_or_array = true;
                    }
                } else if (vdecl->width > 1 && vdecl->type_name.empty()) {
                    lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                    lv->is_vector_or_array = true;
                }
                if (!lv->dimensions.empty()) lv->is_vector_or_array = true;
                if (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t") {
                    lv->is_chandle = true;
                    lv->width = 64;
                    lv->type_name = "chandle";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->is_semaphore || vdecl->type_name == "semaphore") {
                    lv->is_semaphore = true;
                    lv->type_name = "semaphore";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->is_mailbox || vdecl->type_name == "mailbox") {
                    lv->is_mailbox = true;
                    lv->type_name = "mailbox";
                    lv->value = LogicVal(64, 0, 0);
                }
                if (vdecl->type_name == "string") {
                    lv->type_name = "string";
                    lv->value.is_string = true;
                    lv->value.str_val = "";
                }
                if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                    lv->type_name = vdecl->type_name;
                    lv->value = LogicVal::make_real(0.0);
                }
                if (vdecl->init_expr) {
                    if (vdecl->is_dynamic_array) {
                        auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        for (auto& el : elems) {
                            el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                        }
                        lv->dyn_array_data.elements = std::move(elems);
                    } else if (vdecl->is_unpacked_array) {
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        std::vector<LogicVal> elems;
                        if (init_val.is_unpacked) {
                            elems = init_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                            if (elems.size() != lv->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                uint32_t ew = lv->elem_width;
                                uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (init_val.aval >> shift) & mask;
                                uint64_t b = (init_val.bval >> shift) & mask;
                                lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                            }
                        }
                        lv->value = init_val;
                    } else {
                        std::string target_cls = "";
                        if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                            target_cls = vdecl->class_type_name;
                        }
                        if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                            if (cnew->class_type_name.empty() && !target_cls.empty()) {
                                cnew->class_type_name = target_cls;
                            }
                        }
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        if (init_val.is_streaming && init_val.width > lv->width) {
                            throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                        }
                        init_val = pack_tagged_union_if_needed(init_val, vdecl->type_name, vdecl->var_name, lv->width, bp.scope);
                        if (vdecl->type_name == "string") {
                            lv->value = init_val;
                        } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                            lv->value = LogicVal::make_real(init_val.to_real());
                        } else {
                            lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed && init_val.is_signed);
                        }
                    }
                }
                if (vdecl->is_static && !static_key.empty()) {
                    engine.procedural_static_vars[static_key] = lv->value;
                    engine.initialized_procedural_static_vars.insert(static_key);
                }
            }
            return;
        }
        if (!bp.call_stack.empty()) {
            std::string static_key = "";
            bool already_init = false;
            if (vdecl->is_static) {
                static_key = bp.scope + "::" + vdecl->var_name;
                if (engine.initialized_procedural_static_vars.find(static_key) != engine.initialized_procedural_static_vars.end()) {
                    already_init = true;
                }
            }
            uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
            if (!vdecl->packed_dimensions.empty()) {
                uint32_t tot_w = 0;
                for (const auto& pd : vdecl->packed_dimensions) {
                    if (pd.left_expr && pd.right_expr) {
                        LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                        LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                        int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                        int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                        uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                        tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                    }
                }
                if (tot_w > 0) eff_w = tot_w;
            }
            bp.call_stack.back().local_frame.declare_var(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name, vdecl->is_queue, vdecl->is_dynamic_array, vdecl->is_associative_array, vdecl->assoc_key_type, vdecl->assoc_key_width);
            LocalVar* lv = bp.call_stack.back().local_frame.get_var(vdecl->var_name);
            if (lv && vdecl->is_static) {
                lv->is_static = true;
                lv->static_key = static_key;
                if (already_init) {
                    lv->value = engine.procedural_static_vars[static_key];
                    return;
                }
            }
            if (lv && vdecl->is_class_handle) {
                lv->is_class_handle = true;
                lv->class_type_name = vdecl->class_type_name;
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && !vdecl->unpacked_dimensions.empty()) {
                for (const auto& udim : vdecl->unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                    if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    lv->dimensions.push_back(info);
                }
                lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
            }
            if (lv && !vdecl->packed_dimensions.empty()) {
                for (const auto& pdim : vdecl->packed_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                    if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                    lv->dimensions.push_back({b1, b2, false, false, false});
                }
                lv->is_vector_or_array = true;
            } else if (lv && !vdecl->type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                if (tmeta) {
                    for (const auto& d : tmeta->dimensions) {
                        if (d.is_unpacked) {
                            lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                            lv->unpacked_dims++;
                        } else {
                            lv->dimensions.push_back(d);
                        }
                    }
                    lv->is_vector_or_array = true;
                }
            } else if (lv && vdecl->width > 1 && vdecl->type_name.empty()) {
                lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                lv->is_vector_or_array = true;
            }
            if (lv && !lv->dimensions.empty()) lv->is_vector_or_array = true;
            if (lv && (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t")) {
                lv->is_chandle = true;
                lv->width = 64;
                lv->type_name = "chandle";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && (vdecl->is_semaphore || vdecl->type_name == "semaphore")) {
                lv->is_semaphore = true;
                lv->type_name = "semaphore";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && (vdecl->is_mailbox || vdecl->type_name == "mailbox")) {
                lv->is_mailbox = true;
                lv->type_name = "mailbox";
                lv->value = LogicVal(64, 0, 0);
            }
            if (lv && vdecl->type_name == "string") {
                lv->type_name = "string";
                lv->value.is_string = true;
                lv->value.str_val = "";
            }
            if (lv && vdecl->is_unpacked_array) {
                lv->is_unpacked_array = true;
                lv->elem_width = vdecl->elem_width;
                lv->array_size = vdecl->array_size;
                lv->arr_start_idx = vdecl->arr_start_idx;
                lv->arr_end_idx = vdecl->arr_end_idx;
                lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
            }
            if (vdecl->init_expr) {
                if (lv) {
                    if (vdecl->is_dynamic_array) {
                        auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        for (auto& el : elems) {
                            el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                        }
                        lv->dyn_array_data.elements = std::move(elems);
                    } else if (vdecl->is_unpacked_array) {
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        std::vector<LogicVal> elems;
                        if (init_val.is_unpacked) {
                            elems = init_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                            if (elems.size() != lv->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                                uint32_t ew = lv->elem_width;
                                uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (init_val.aval >> shift) & mask;
                                uint64_t b = (init_val.bval >> shift) & mask;
                                lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                            }
                        }
                        lv->value = init_val;
                    } else {
                        std::string target_cls = "";
                        if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                            target_cls = vdecl->class_type_name;
                        }
                        if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                            if (cnew->class_type_name.empty() && !target_cls.empty()) {
                                cnew->class_type_name = target_cls;
                            }
                        }
                        LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                        if (init_val.is_streaming && init_val.width > lv->width) {
                            throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                        }
                        init_val = pack_tagged_union_if_needed(init_val, vdecl->type_name, vdecl->var_name, lv->width, bp.scope);
                        if (vdecl->type_name == "string") {
                            lv->value = init_val;
                        } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                            lv->value = LogicVal::make_real(init_val.to_real());
                        } else {
                            lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed && init_val.is_signed);
                        }
                    }
                }
                if (vdecl->is_static && !static_key.empty()) {
                    engine.procedural_static_vars[static_key] = lv->value;
                    engine.initialized_procedural_static_vars.insert(static_key);
                }
            }
            return;
        }
        if (!expr_eval.get_context().has_active_frame()) {
            expr_eval.get_context().push_frame(bp.scope);
        }
        uint32_t eff_w = resolve_vdecl_width(vdecl->is_class_handle);
        if (!vdecl->packed_dimensions.empty()) {
            uint32_t tot_w = 0;
            for (const auto& pd : vdecl->packed_dimensions) {
                if (pd.left_expr && pd.right_expr) {
                    LogicVal msb_v = eval_expr(pd.left_expr.get(), bp.scope);
                    LogicVal lsb_v = eval_expr(pd.right_expr.get(), bp.scope);
                    int64_t m = msb_v.is_unknown() ? 0 : (int64_t)msb_v.aval;
                    int64_t l = lsb_v.is_unknown() ? 0 : (int64_t)lsb_v.aval;
                    uint32_t dim_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                    tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                }
            }
            if (tot_w > 0) eff_w = tot_w;
        }
        expr_eval.get_context().declare_local(vdecl->var_name, eff_w, vdecl->is_signed, vdecl->type_name);
        LocalVar* lv = expr_eval.get_context().lookup_local(vdecl->var_name);
        if (lv) {
            if (vdecl->is_queue) {
                lv->is_queue = true;
                lv->queue_data = QueueObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
            }
            if (vdecl->is_dynamic_array) {
                lv->is_dynamic_array = true;
                lv->dyn_array_data = DynamicArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed);
            }
            if (vdecl->is_associative_array) {
                lv->is_associative_array = true;
                bool is_2st = (vdecl->type_name == "bit" || vdecl->type_name == "int" || vdecl->type_name == "byte" || vdecl->type_name == "shortint" || vdecl->type_name == "longint");
                lv->assoc_array_data = AssociativeArrayObject(vdecl->var_name, vdecl->width, vdecl->is_signed, vdecl->assoc_key_type, vdecl->assoc_key_width, is_2st);
                if (vdecl->init_expr) {
                    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    lv->assoc_array_data.has_default_val = true;
                                    lv->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                    }
                }
            }
            if (vdecl->is_unpacked_array) {
                lv->is_unpacked_array = true;
                lv->elem_width = vdecl->elem_width;
                lv->array_size = vdecl->array_size;
                lv->arr_start_idx = vdecl->arr_start_idx;
                lv->arr_end_idx = vdecl->arr_end_idx;
                lv->unpacked_elements.assign(vdecl->array_size, LogicVal::make_x(vdecl->elem_width));
            }
            if (vdecl->is_class_handle) {
                lv->is_class_handle = true;
                lv->class_type_name = vdecl->class_type_name;
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_chandle || vdecl->type_name == "chandle" || vdecl->type_name == "chandle_t") {
                lv->is_chandle = true;
                lv->width = 64;
                lv->type_name = "chandle";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_semaphore || vdecl->type_name == "semaphore") {
                lv->is_semaphore = true;
                lv->type_name = "semaphore";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->is_mailbox || vdecl->type_name == "mailbox") {
                lv->is_mailbox = true;
                lv->type_name = "mailbox";
                lv->value = LogicVal(64, 0, 0);
            }
            if (vdecl->type_name == "string") {
                lv->type_name = "string";
                lv->value.is_string = true;
                lv->value.str_val = "";
            }
            if (!vdecl->unpacked_dimensions.empty()) {
                for (const auto& udim : vdecl->unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                    if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    lv->dimensions.push_back(info);
                }
                lv->unpacked_dims = (uint32_t)lv->dimensions.size();
                if (!lv->is_unpacked_array && !vdecl->is_dynamic_array && !vdecl->is_queue && !vdecl->is_associative_array) {
                    lv->is_unpacked_array = true;
                    lv->elem_width = vdecl->width;
                    uint32_t tot = 1;
                    for (const auto& d : lv->dimensions) {
                        if (d.is_unpacked) tot *= (uint32_t)d.size();
                    }
                    lv->array_size = tot;
                    lv->arr_start_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].left;
                    lv->arr_end_idx = lv->dimensions.empty() ? 0 : lv->dimensions[0].right;
                    lv->unpacked_elements.assign(tot, LogicVal::make_x(lv->elem_width));
                }
            }
            if (!vdecl->packed_dimensions.empty()) {
                for (const auto& pdim : vdecl->packed_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (pdim.left_expr) b1 = eval_expr(pdim.left_expr.get(), bp.scope).to_signed();
                    if (pdim.right_expr) b2 = eval_expr(pdim.right_expr.get(), bp.scope).to_signed();
                    lv->dimensions.push_back({b1, b2, false, false, false});
                }
                lv->is_vector_or_array = true;
            } else if (!vdecl->type_name.empty()) {
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(vdecl->type_name);
                if (tmeta) {
                    for (const auto& d : tmeta->dimensions) {
                        if (d.is_unpacked) {
                            lv->dimensions.insert(lv->dimensions.begin() + lv->unpacked_dims, d);
                            lv->unpacked_dims++;
                        } else {
                            lv->dimensions.push_back(d);
                        }
                    }
                    lv->is_vector_or_array = true;
                }
            } else if (vdecl->width > 1 && vdecl->type_name.empty()) {
                lv->dimensions.push_back({(int64_t)(vdecl->width - 1), 0, false, false, false});
                lv->is_vector_or_array = true;
            }
            if (!lv->dimensions.empty()) lv->is_vector_or_array = true;
            if (vdecl->init_expr) {
                if (vdecl->is_dynamic_array) {
                    auto elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                    for (auto& el : elems) {
                        el = LogicOps::cast_width(el, lv->dyn_array_data.elem_width, lv->dyn_array_data.is_signed);
                    }
                    lv->dyn_array_data.elements = std::move(elems);
                } else if (vdecl->is_unpacked_array) {
                    LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                    std::vector<LogicVal> elems;
                    if (init_val.is_unpacked) {
                        elems = init_val.unpacked_elements;
                    } else {
                        elems = expr_eval.eval_array_expr(vdecl->init_expr.get(), bp.scope);
                    }
                    if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(vdecl->init_expr.get()) || dynamic_cast<ConcatNode*>(vdecl->init_expr.get())) {
                        if (elems.size() != lv->unpacked_elements.size()) {
                            throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                std::to_string(elems.size()) + ") does not match target array size (" +
                                std::to_string(lv->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                        }
                        for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                            lv->unpacked_elements[i] = LogicOps::cast_width(elems[i], lv->elem_width, lv->is_signed);
                        }
                    } else {
                        for (size_t i = 0; i < lv->unpacked_elements.size(); ++i) {
                            uint32_t ew = lv->elem_width;
                            uint32_t shift = (uint32_t)((lv->unpacked_elements.size() - 1 - i) * ew);
                            uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                            uint64_t a = (init_val.aval >> shift) & mask;
                            uint64_t b = (init_val.bval >> shift) & mask;
                            lv->unpacked_elements[i] = LogicVal(ew, a, b, lv->is_signed);
                        }
                    }
                    lv->value = init_val;
                } else {
                    std::string target_cls = "";
                    if (vdecl->is_class_handle && !vdecl->class_type_name.empty()) {
                        target_cls = vdecl->class_type_name;
                    }
                    if (auto cnew = dynamic_cast<ClassNewNode*>(vdecl->init_expr.get())) {
                        if (cnew->class_type_name.empty() && !target_cls.empty()) {
                            cnew->class_type_name = target_cls;
                        }
                    }
                    LogicVal init_val = eval_expr(vdecl->init_expr.get(), bp.scope);
                    if (init_val.is_streaming && init_val.width > lv->width) {
                        throw std::runtime_error("Stream is wider than assignment target (" + std::to_string(init_val.width) + " > " + std::to_string(lv->width) + ") per IEEE 1800-2023 11.4.14.3");
                    }
                    if (vdecl->type_name == "string") {
                        lv->value = init_val;
                    } else if (vdecl->type_name == "real" || vdecl->type_name == "shortreal") {
                        lv->value = LogicVal::make_real(init_val.to_real());
                    } else {
                        lv->value = LogicOps::cast_width(init_val, lv->width, lv->is_signed);
                    }
                }
            }
        }
        return;
    }

    if (auto for_stmt = dynamic_cast<ForStatementNode*>(stmt)) {
        expr_eval.get_context().push_frame(bp.scope + ".for");
        if (for_stmt->init_stmt) execute_statement(for_stmt->init_stmt.get(), bp);

        uint64_t for_iters = 0;
        while (eval_expr(for_stmt->condition.get(), bp.scope).to_bool()) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : for_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (for_stmt->step_stmt) execute_statement(for_stmt->step_stmt.get(), bp);
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            for_iters++;
            if (for_iters > 2000000) {
                std::cout << "[ERROR FOR LOOP] for loop in " << bp.scope << " exceeded 2000000 iters!\n" << std::flush;
                break;
            }
        }
        expr_eval.get_context().pop_frame();
        return;
    }

    if (auto fe_stmt = dynamic_cast<ForeachStatementNode*>(stmt)) {
        std::vector<ArrayDimInfo> dims;
        // 1. Check local variable
        if (expr_eval.get_context().has_active_frame()) {
            LocalVar* local = expr_eval.get_context().lookup_local(fe_stmt->array_name);
            if (local) {
                if (!local->dimensions.empty()) {
                    dims = local->dimensions;
                } else if (local->is_dynamic_array) {
                    dims.push_back({0, (int64_t)local->dyn_array_data.size() - 1, true, true, false});
                } else if (local->is_queue) {
                    dims.push_back({0, (int64_t)local->queue_data.size() - 1, true, false, true});
                }
            }
        }
        // 2. Check call stack
        if (dims.empty() && !bp.call_stack.empty()) {
            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(fe_stmt->array_name);
                if (local) {
                    if (!local->dimensions.empty()) {
                        dims = local->dimensions;
                    } else if (local->is_dynamic_array) {
                        dims.push_back({0, (int64_t)local->dyn_array_data.size() - 1, true, true, false});
                    } else if (local->is_queue) {
                        dims.push_back({0, (int64_t)local->queue_data.size() - 1, true, false, true});
                    }
                    break;
                }
            }
        }
        // 3. Check class member in current_this
        if (dims.empty() && expr_eval.get_current_this()) {
            auto obj = expr_eval.get_current_this();
            if (obj->has_dynamic_array(fe_stmt->array_name)) {
                auto da = obj->get_dynamic_array(fe_stmt->array_name);
                dims.push_back({0, (int64_t)da->size() - 1, true, true, false});
            } else if (obj->class_def) {
                auto mvar = obj->class_def->find_member_var(fe_stmt->array_name);
                if (mvar) {
                    for (const auto& udim : mvar->unpacked_dimensions) {
                        int64_t b1 = 0, b2 = 0;
                        if (udim.first) b1 = eval_expr(udim.first.get(), bp.scope).to_signed();
                        if (udim.second) b2 = eval_expr(udim.second.get(), bp.scope).to_signed();
                        dims.push_back({b1, b2, true, false, false});
                    }
                }
            }
        }
        // 4. Check engine dynamic array / queue
        if (dims.empty()) {
            DynamicArrayObject* da = engine.get_dynamic_array(fe_stmt->array_name, bp.scope);
            if (da) {
                dims.push_back({0, (int64_t)da->size() - 1, true, true, false});
            } else {
                QueueObject* q = engine.get_queue(fe_stmt->array_name, bp.scope);
                if (q) {
                    dims.push_back({0, (int64_t)q->size() - 1, true, false, true});
                }
            }
        }
        // 5. Check engine.memory_map
        if (dims.empty()) {
            std::string scoped_var = bp.scope.empty() ? fe_stmt->array_name : (bp.scope + "." + fe_stmt->array_name);
            std::string mem_key = "";
            if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
            else if (engine.memory_map.find(fe_stmt->array_name) != engine.memory_map.end()) mem_key = fe_stmt->array_name;
            if (!mem_key.empty()) {
                const auto& mem = engine.memory_map.at(mem_key);
                dims = mem.dimensions;
            }
        }
        // 6. Check engine.var_dimensions
        if (dims.empty()) {
            std::string scoped_var = bp.scope.empty() ? fe_stmt->array_name : (bp.scope + "." + fe_stmt->array_name);
            if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
                dims = engine.var_dimensions.at(scoped_var).dimensions;
            } else if (engine.var_dimensions.find(fe_stmt->array_name) != engine.var_dimensions.end()) {
                dims = engine.var_dimensions.at(fe_stmt->array_name).dimensions;
            }
        }
        // 7. Check engine.netlist
        if (dims.empty()) {
            size_t nid = engine.get_net_id(bp.scope, fe_stmt->array_name);
            if (nid != (size_t)-1) {
                const auto& net = engine.netlist[nid];
                if (net.width > 1) {
                    dims.push_back({(int64_t)net.width - 1, 0, false, false, false});
                }
            }
        }

        expr_eval.get_context().push_frame(bp.scope + ".foreach");
        for (const auto& var : fe_stmt->loop_vars) {
            if (!var.empty()) {
                expr_eval.get_context().declare_local(var, 32, true);
            }
        }

        std::function<void(size_t)> run_dim = [&](size_t dim_idx) {
            if (has_returned(bp) || bp.loop_break) return;
            if (dim_idx >= fe_stmt->loop_vars.size() || dim_idx >= dims.size()) {
                for (auto& s : fe_stmt->body) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) break;
                    execute_statement(s.get(), bp);
                }
                if (bp.loop_continue) bp.loop_continue = false;
                return;
            }

            const auto& dim = dims[dim_idx];
            const std::string& var = fe_stmt->loop_vars[dim_idx];

            if (dim.size() <= 0 || ((dim.is_dynamic || dim.is_queue) && dim.right < dim.left)) {
                return;
            }

            int64_t start = dim.left;
            int64_t end = dim.right;
            int64_t step = (start <= end) ? 1 : -1;

            for (int64_t val = start; ; val += step) {
                if (has_returned(bp) || bp.loop_break) break;
                if (!var.empty()) {
                    expr_eval.get_context().set_local_value(var, LogicVal::make_known(32, (uint64_t)val));
                }
                run_dim(dim_idx + 1);
                if (has_returned(bp) || bp.loop_break) break;
                if (val == end) break;
            }
        };

        if (!dims.empty() && !fe_stmt->loop_vars.empty()) {
            run_dim(0);
        }
        if (bp.loop_break) bp.loop_break = false;
        expr_eval.get_context().pop_frame();
        return;
    }

    if (auto while_stmt = dynamic_cast<WhileStatementNode*>(stmt)) {
        uint64_t while_iters = 0;
        while (eval_expr(while_stmt->condition.get(), bp.scope).to_bool()) {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : while_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            while_iters++;
            if (while_iters > 2000000) {
                std::cout << "[ERROR WHILE LOOP] while loop in " << bp.scope << " exceeded 2000000 iters!\n" << std::flush;
                break;
            }
        }
        return;
    }

    if (auto do_while_stmt = dynamic_cast<DoWhileStatementNode*>(stmt)) {
        uint64_t iters = 0;
        do {
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : do_while_stmt->body) {
                if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (bp.completed || !engine.scheduler.is_active() || has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (bp.completed || !engine.scheduler.is_active() || !bp.disabled_block.empty()) break;
            iters++;
            if (iters > 100000) break;
        } while (eval_expr(do_while_stmt->condition.get(), bp.scope).to_bool());
        return;
    }

    if (auto rep_stmt = dynamic_cast<RepeatStatementNode*>(stmt)) {
        LogicVal count_val = eval_expr(rep_stmt->count_expr.get(), bp.scope);
        uint64_t count = count_val.is_unknown() ? 0 : count_val.aval;
        if (count > 50000) {
            std::cout << "[ERROR REPEAT LOOP] repeat in " << bp.scope << " exceeded 50000 count (" << count << ")!\n" << std::flush;
            count = 50000;
        }
        for (uint64_t i = 0; i < count; ++i) {
            if (has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : rep_stmt->body) {
                if (has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
            }
            if (has_returned(bp) || !bp.disabled_block.empty()) break;
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (!bp.disabled_block.empty()) break;
        }
        return;
    }

    if (auto fv_stmt = dynamic_cast<ForeverStatementNode*>(stmt)) {
        while (engine.scheduler.is_active() && !bp.completed && !bp.is_delayed && bp.waiting_event_id == (size_t)-1 && !bp.is_waiting_sync && !bp.is_waiting_cycle) {
            if (has_returned(bp) || bp.loop_break || !bp.disabled_block.empty()) break;
            for (auto& s : fv_stmt->body) {
                if (has_returned(bp) || bp.loop_break || bp.loop_continue || !bp.disabled_block.empty()) break;
                execute_statement(s.get(), bp);
                if (!engine.scheduler.is_active() || bp.completed || bp.is_delayed || bp.waiting_event_id != (size_t)-1 || bp.is_waiting_sync || bp.is_waiting_cycle || !bp.disabled_block.empty()) break;
            }
            if (bp.loop_break) {
                bp.loop_break = false;
                break;
            }
            if (bp.loop_continue) {
                bp.loop_continue = false;
            }
            if (!bp.disabled_block.empty()) break;
        }
        return;
    }

    if (auto if_stmt = dynamic_cast<IfStatementNode*>(stmt)) {
        if (if_stmt->modifier == DecisionModifier::NONE) {
            LogicVal cond = eval_expr(if_stmt->condition.get(), bp.scope);
            if (cond.to_bool()) {
                for (auto& s : if_stmt->then_branch) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return;
                }
            } else {
                for (auto& s : if_stmt->else_branch) {
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp) || bp.loop_break || bp.loop_continue) return;
                }
            }
            return;
        }

        // Handle unique, unique0, priority if chain (§12.5)
        struct IfArm {
            ExpressionNode* cond;
            const std::vector<std::unique_ptr<StatementNode>>* body;
        };
        std::vector<IfArm> arms;
        arms.push_back({ if_stmt->condition.get(), &if_stmt->then_branch });

        const IfStatementNode* cur = if_stmt;
        const std::vector<std::unique_ptr<StatementNode>>* final_else = nullptr;

        while (cur->else_branch.size() == 1) {
            auto next_if = dynamic_cast<const IfStatementNode*>(cur->else_branch[0].get());
            if (next_if && next_if->modifier == DecisionModifier::NONE) {
                arms.push_back({ next_if->condition.get(), &next_if->then_branch });
                cur = next_if;
            } else {
                break;
            }
        }
        if (!cur->else_branch.empty()) {
            final_else = &cur->else_branch;
        }

        std::string loc_file = !if_stmt->src_file.empty() ? if_stmt->src_file : "unknown";
        size_t loc_line = if_stmt->src_line;

        if (if_stmt->modifier == DecisionModifier::PRIORITY) {
            int first_match = -1;
            bool any_cond_unknown = false;
            for (size_t i = 0; i < arms.size(); ++i) {
                LogicVal cv = eval_expr(arms[i].cond, bp.scope);
                if (cv.is_unknown()) any_cond_unknown = true;
                if (cv.to_bool()) {
                    first_match = (int)i;
                    break;
                }
            }
            if (first_match >= 0) {
                for (auto& s : *arms[first_match].body) {
                    if (has_returned(bp)) return;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp)) return;
                    if (!engine.scheduler.is_active()) return;
                }
            } else if (final_else) {
                for (auto& s : *final_else) {
                    if (has_returned(bp)) return;
                    execute_statement(s.get(), bp);
                    if (has_returned(bp)) return;
                    if (!engine.scheduler.is_active()) return;
                }
            } else if (!any_cond_unknown) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: priority if/case condition failed to match");
            }
            return;
        }

        // UNIQUE or UNIQUE0
        int match_count = 0;
        int first_match = -1;
        bool any_cond_unknown = false;
        for (size_t i = 0; i < arms.size(); ++i) {
            LogicVal cv = eval_expr(arms[i].cond, bp.scope);
            if (cv.is_unknown()) any_cond_unknown = true;
            if (cv.to_bool()) {
                match_count++;
                if (first_match < 0) first_match = (int)i;
            }
        }

        if (!any_cond_unknown) {
            if (match_count > 1) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case multiple conditions matched simultaneously");
            } else if (match_count == 0 && if_stmt->modifier == DecisionModifier::UNIQUE && !final_else) {
                report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case condition failed to match");
            }
        }

        if (first_match >= 0) {
            for (auto& s : *arms[first_match].body) {
                if (has_returned(bp)) return;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return;
                if (!engine.scheduler.is_active()) return;
            }
        } else if (final_else) {
            for (auto& s : *final_else) {
                if (has_returned(bp)) return;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return;
                if (!engine.scheduler.is_active()) return;
            }
        }
        return;
    }

    if (auto case_stmt = dynamic_cast<CaseStatementNode*>(stmt)) {
        LogicVal sel_val = eval_expr(case_stmt->selector.get(), bp.scope);
        const CaseItem* default_item = nullptr;

        auto test_match = [&](ExpressionNode* expr) -> bool {
            if (!expr) return false;
            LogicVal item_val = eval_expr(expr, bp.scope);
            if (case_stmt->case_type == CaseType::CASEZ) {
                return LogicOps::casez_eq(sel_val, item_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASEX) {
                return LogicOps::casex_eq(sel_val, item_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASE_INSIDE) {
                return LogicOps::casez_eq(item_val, sel_val).to_bool();
            } else if (case_stmt->case_type == CaseType::CASE_MATCHES) {
                return true;
            } else {
                return LogicOps::case_eq(sel_val, item_val).to_bool();
            }
        };

        auto in_range = [](const LogicVal& v, const LogicVal& lo, const LogicVal& hi) -> bool {
            if (v.is_unknown() || lo.is_unknown() || hi.is_unknown()) return false;
            if (v.is_signed) {
                int64_t val = v.to_signed();
                int64_t l = lo.to_signed();
                int64_t h = hi.to_signed();
                return (l <= val && val <= h) || (h <= val && val <= l);
            } else {
                uint64_t val = v.aval;
                uint64_t l = lo.aval;
                uint64_t h = hi.aval;
                return (l <= val && val <= h) || (h <= val && val <= l);
            }
        };

        if (case_stmt->modifier == DecisionModifier::NONE) {
            bool branch_taken = false;
            for (const auto& item : case_stmt->items) {
                if (item.is_default) {
                    default_item = &item;
                    continue;
                }

                bool item_matched = false;
                for (const auto& r : item.range_exprs) {
                    LogicVal low = eval_expr(r.first.get(), bp.scope);
                    LogicVal high = eval_expr(r.second.get(), bp.scope);
                    if (in_range(sel_val, low, high)) {
                        item_matched = true;
                        break;
                    }
                }
                if (!item_matched && !item.match_exprs.empty()) {
                    for (const auto& m_expr : item.match_exprs) {
                        if (test_match(m_expr.get())) {
                            item_matched = true;
                            break;
                        }
                    }
                } else if (!item_matched && item.match_expr) {
                    item_matched = test_match(item.match_expr.get());
                }

                if (item_matched) {
                    for (auto& s : item.statements) {
                        execute_statement(s.get(), bp);
                        if (!engine.scheduler.is_active()) return;
                    }
                    branch_taken = true;
                    break;
                }
            }
            if (!branch_taken && default_item) {
                for (auto& s : default_item->statements) {
                    execute_statement(s.get(), bp);
                    if (!engine.scheduler.is_active()) return;
                }
            }
            return;
        }

        // Modified case: PRIORITY, UNIQUE, UNIQUE0
        std::string loc_file = !case_stmt->src_file.empty() ? case_stmt->src_file : "unknown";
        size_t loc_line = case_stmt->src_line;

        const CaseItem* first_matched_item = nullptr;
        int match_count = 0;

        for (const auto& item : case_stmt->items) {
            if (item.is_default) {
                default_item = &item;
                continue;
            }

            bool item_matched = false;
            for (const auto& r : item.range_exprs) {
                LogicVal low = eval_expr(r.first.get(), bp.scope);
                LogicVal high = eval_expr(r.second.get(), bp.scope);
                if (in_range(sel_val, low, high)) {
                    item_matched = true;
                    break;
                }
            }
            if (!item_matched && !item.match_exprs.empty()) {
                for (const auto& m_expr : item.match_exprs) {
                    if (test_match(m_expr.get())) {
                        item_matched = true;
                        break;
                    }
                }
            } else if (!item_matched && item.match_expr) {
                item_matched = test_match(item.match_expr.get());
            }

            if (item_matched) {
                match_count++;
                if (!first_matched_item) {
                    first_matched_item = &item;
                }
            }
        }

        if (!sel_val.is_unknown()) {
            if (case_stmt->modifier == DecisionModifier::PRIORITY) {
                if (match_count == 0 && !default_item) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: priority if/case condition failed to match");
                }
            } else {
                // UNIQUE or UNIQUE0
                if (match_count > 1) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case multiple conditions matched simultaneously");
                } else if (match_count == 0 && case_stmt->modifier == DecisionModifier::UNIQUE && !default_item) {
                    report_rt_violation(loc_file, loc_line, "RT-VIOLATION: unique if/case condition failed to match");
                }
            }
        }

        if (first_matched_item) {
            for (auto& s : first_matched_item->statements) {
                if (has_returned(bp)) return;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return;
                if (!engine.scheduler.is_active()) return;
            }
        } else if (default_item) {
            for (auto& s : default_item->statements) {
                if (has_returned(bp)) return;
                execute_statement(s.get(), bp);
                if (has_returned(bp)) return;
                if (!engine.scheduler.is_active()) return;
            }
        }
        return;
    }

    if (auto rcs = dynamic_cast<RandCaseStatementNode*>(stmt)) {
        std::vector<int64_t> weights;
        weights.reserve(rcs->items.size());
        int64_t total_weight = 0;
        for (const auto& item : rcs->items) {
            int64_t w = 0;
            if (item.weight) {
                LogicVal wv = eval_expr(item.weight.get(), bp.scope);
                int64_t sw = wv.to_signed();
                if (sw > 0) w = sw;
            }
            weights.push_back(w);
            total_weight += w;
        }
        if (total_weight > 0) {
            std::uniform_int_distribution<int64_t> dist(0, total_weight - 1);
            int64_t r = dist(engine.rng);
            int64_t cum = 0;
            for (size_t i = 0; i < rcs->items.size(); ++i) {
                if (weights[i] <= 0) continue;
                cum += weights[i];
                if (r < cum) {
                    if (rcs->items[i].stmt) {
                        execute_statement(rcs->items[i].stmt.get(), bp);
                    }
                    break;
                }
            }
        }
        return;
    }

    if (auto rseq = dynamic_cast<RandSequenceStatementNode*>(stmt)) {
        execute_randsequence(rseq, bp);
        return;
    }

    if (auto sc = dynamic_cast<SysCastStatementNode*>(stmt)) {
        SysCastCallNode call(sc->dest_expr ? sc->dest_expr->clone() : nullptr,
                             sc->src_expr ? sc->src_expr->clone() : nullptr);
        LogicVal res = expr_eval.eval(&call, bp.scope);
        if (res.aval == 0) {
            throw std::runtime_error("[CAS-CAST-ERR] Runtime error: $cast failed (incompatible class types or invalid handle)");
        }
        return;
    }

    if (auto vc = dynamic_cast<VoidCastStatementNode*>(stmt)) {
        if (vc->expr) {
            eval_expr(vc->expr.get(), bp.scope);
        }
        return;
    }

    if (auto asrt = dynamic_cast<AssertPropertyStatementNode*>(stmt)) {
        if (asrt->is_expect) {
            return;
        }

        PropertyNode* pnode = asrt->inlined_property.get();
        if (!pnode && !asrt->property_name.empty()) {
            std::string full_p = bp.scope.empty() ? asrt->property_name : (bp.scope + "." + asrt->property_name);
            if (engine.property_defs.count(full_p)) pnode = engine.property_defs[full_p].get();
            else if (engine.property_defs.count(asrt->property_name)) pnode = engine.property_defs[asrt->property_name].get();
        }

        auto is_known_true = [](const LogicVal& v) -> bool {
            if (v.is_real) return v.real_val != 0.0;
            if (v.is_string) return !v.str_val.empty();
            if (v.width <= 64) return (v.aval & ~v.bval) != 0;
            for (size_t i = 0; i < v.wide_aval.size(); ++i) {
                uint64_t b = (i < v.wide_bval.size()) ? v.wide_bval[i] : 0ULL;
                if ((v.wide_aval[i] & ~b) != 0) return true;
            }
            return false;
        };

        if (pnode && pnode->disable_expr) {
            LogicVal dis_val = expr_eval.eval(pnode->disable_expr.get(), bp.scope);
            if (is_known_true(dis_val) || dis_val.is_unknown()) return;
        }

        size_t rst_nid = engine.get_net_id(bp.scope, "rst_ni");
        if (rst_nid == (size_t)-1) rst_nid = engine.get_net_id(bp.scope, "rst_n");
        if (rst_nid != (size_t)-1) {
            const auto& rst_val = engine.netlist[rst_nid].value;
            if (rst_val.is_unknown() || rst_val.aval == 0) return;
        }

        bool passed = true;
        if (pnode) {
            if (pnode->imp_type != ImplicationType::NONE) {
                if (pnode->antecedent) {
                    LogicVal ante_val = expr_eval.eval(pnode->antecedent.get(), bp.scope);
                    if (is_known_true(ante_val)) {
                        if (pnode->consequent) {
                            LogicVal con_val = expr_eval.eval(pnode->consequent.get(), bp.scope);
                            passed = is_known_true(con_val);
                        }
                    } else {
                        passed = true;
                    }
                }
            } else if (pnode->antecedent) {
                LogicVal res = expr_eval.eval(pnode->antecedent.get(), bp.scope);
                passed = is_known_true(res);
            }
        }
        if (passed) {
            for (auto& s : asrt->pass_statements) execute_statement(s.get(), bp);
        } else {
            if (!asrt->fail_statements.empty()) {
                for (auto& s : asrt->fail_statements) execute_statement(s.get(), bp);
            } else {
                std::cerr << "[CAS ASSERT ERROR] Assertion failed at time " << engine.get_sim_time() << "\n";
            }
        }
        return;
    }

    if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
        std::string ev_name = trig->event_name;
        for (const auto& idx : trig->index_exprs) {
            if (idx) {
                auto val = expr_eval.eval(idx.get(), bp.scope);
                if (val.is_string) {
                    ev_name += "[" + val.str_val + "]";
                } else {
                    ev_name += "[" + std::to_string(val.aval) + "]";
                }
            }
        }
        engine.scheduler.trigger_named_event(ev_name, bp.scope, trig->is_nonblocking);
        return;
    }

    if (auto tcall = dynamic_cast<TaskCallNode*>(stmt)) {
        if (tcall->task_name == "super.new") {
            ClassObject* cur_obj = expr_eval.get_current_this();
            const ClassNode* cur_cls = expr_eval.get_current_class_def();
            if (cur_obj && cur_cls) {
                const ClassNode* base_cls = cur_cls->base_class ? cur_cls->base_class : (!cur_cls->base_class_name.empty() ? engine.get_class_def(cur_cls->base_class_name) : nullptr);
                if (base_cls) {
                    FunctionNode* base_ctor = const_cast<ClassNode*>(base_cls)->get_constructor();
                    if (base_ctor) {
                        std::vector<LogicVal> arg_vals;
                        for (auto& a : tcall->args) arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                        LogicVal dummy;
                        expr_eval.eval_class_method(cur_obj, base_ctor, arg_vals, dummy);
                    }
                }
            }
            return;
        }

        std::string tname = tcall->task_name;
        auto colons = tname.find("::");
        if (colons != std::string::npos && tcall->class_type_name.empty()) {
            tcall->class_type_name = tname.substr(0, colons);
            tcall->task_name = tname.substr(colons + 2);
        }

        if (!tcall->class_type_name.empty()) {
            const ClassNode* cls = engine.get_class_def(tcall->class_type_name);
            if (cls) {
                TaskNode* task_node = cls->get_task(tcall->task_name);
                FunctionNode* func_node = cls->get_function(tcall->task_name);
                if (func_node) {
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : tcall->args) arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                    LogicVal dummy;
                    expr_eval.eval_static_class_method(tcall->class_type_name, func_node, arg_vals, dummy, &tcall->args, bp.scope);
                    return;
                }
                if (task_node) {
                    const ClassNode* prev_cd = expr_eval.get_current_class_def();
                    expr_eval.set_current_class_def(cls);
                    std::string frame_name = tcall->class_type_name + "::" + task_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    for (size_t i = 0; i < task_node->ports.size(); ++i) {
                        const auto& p = task_node->ports[i];
                        uint32_t w = 32;
                        if (p.msb_expr && p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(p.name, w, p.is_signed, p.type_name);
                        if (i < tcall->args.size()) {
                            LogicVal arg_v = eval_expr(tcall->args[i].get(), bp.scope);
                            expr_eval.get_context().set_local_value(p.name, arg_v);
                        } else if (p.default_value) {
                            LogicVal def_v = eval_expr(p.default_value.get(), bp.scope);
                            expr_eval.get_context().set_local_value(p.name, def_v);
                        }
                    }
                    std::string saved_scope = bp.scope;
                    bp.scope = tcall->class_type_name;

                    for (auto& s : task_node->get_body()) {
                        if (has_returned(bp)) break;
                        execute_statement(s.get(), bp);
                        if (has_returned(bp)) break;
                    }

                    bp.scope = saved_scope;
                    expr_eval.set_current_class_def(prev_cd);
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_class_def(prev_cd);
                    return;
                }
            }
        }

        if (!tcall->task_name.empty() && tcall->task_name[0] == '$') {
            VpiSystfImpl* systf = VpiRuntime::find_systf(tcall->task_name);
            if (systf && systf->data.calltf) {
                systf->data.calltf(systf->data.user_data);
                return;
            }
        }

        if (tcall->task_name == "$finish" || tcall->task_name == "$stop") {
            AsyncTraceBuffer::instance().flush();
            for (auto& pair : engine.open_files) {
                if (pair.second.stream) pair.second.stream->flush();
                if (pair.second.fp) std::fflush(pair.second.fp);
            }
            if (engine.is_finish_msg_allowed()) {
                std::cout << "[CAS $finish] Simulation Terminated at time " << engine.get_sim_time() << ".\n";
            }
            engine.scheduler.terminate();
            bp.completed = true;
            return;
        }

        if (tcall->task_name == "$printtimescale") {
            std::string target_name = "";
            if (!tcall->args.empty() && tcall->args[0]) {
                if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                    target_name = id->name;
                } else if (auto ma = dynamic_cast<MemberAccessNode*>(tcall->args[0].get())) {
                    target_name = ma->var_name + "." + ma->member_name;
                }
            }
            if (target_name.empty()) {
                if (!bp.call_stack.empty()) {
                    auto& cf = bp.call_stack.back();
                    if (cf.this_obj && cf.this_obj->class_def) {
                        target_name = cf.this_obj->class_def->name;
                    } else if (cf.task_node && !cf.task_node->scope.empty()) {
                        target_name = cf.task_node->scope;
                    }
                }
                if (target_name.empty()) {
                    if (expr_eval.get_current_class_def()) {
                        target_name = expr_eval.get_current_class_def()->name;
                    } else if (!bp.scope.empty()) {
                        target_name = bp.scope;
                    } else {
                        target_name = "$unit";
                    }
                }
            }
            auto it = engine.timescale_map.find(target_name);
            if (it == engine.timescale_map.end()) {
                if (!bp.scope.empty()) it = engine.timescale_map.find(bp.scope + "." + target_name);
            }
            if (it != engine.timescale_map.end()) {
                std::cout << "Time scale of (" << target_name << ") is " << it->second.first << " / " << it->second.second << "\n";
            } else {
                std::cout << "Time scale of (" << target_name << ") is " << Lexer::global_time_unit_str << " / " << Lexer::global_time_precision_str << "\n";
            }
            return;
        }

        if (tcall->task_name == "$readmemh" || tcall->task_name == "$readmemb") {
            if (tcall->args.size() < 2) return;
            bool is_hex = (tcall->task_name == "$readmemh");
            LogicVal fn_val = eval_expr(tcall->args[0].get(), bp.scope);
            std::string filename = fn_val.is_string ? fn_val.str_val : "";
            if (filename.empty()) return;

            std::string mem_name = "";
            if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[1].get())) {
                mem_name = id->name;
            } else if (auto ma = dynamic_cast<MemberAccessNode*>(tcall->args[1].get())) {
                mem_name = ma->var_name + "." + ma->member_name;
            }

            MemoryArray* target_mem = nullptr;
            AssociativeArrayObject* target_assoc = nullptr;
            std::string cur_s = bp.scope;
            while (!cur_s.empty()) {
                std::string scoped_m = cur_s + "." + mem_name;
                auto it = engine.memory_map.find(scoped_m);
                if (it != engine.memory_map.end()) {
                    target_mem = &it->second;
                    break;
                }
                auto dot_pos = cur_s.rfind('.');
                if (dot_pos == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot_pos);
            }
            if (!target_mem) {
                auto it = engine.memory_map.find(mem_name);
                if (it != engine.memory_map.end()) {
                    target_mem = &it->second;
                }
            }
            if (!target_mem) {
                for (auto& kv : engine.memory_map) {
                    if (kv.first.size() >= mem_name.size() &&
                        kv.first.substr(kv.first.size() - mem_name.size()) == mem_name) {
                        target_mem = &kv.second;
                        break;
                    }
                }
            }
            if (!target_mem) {
                target_assoc = engine.get_assoc_array(mem_name, bp.scope);
                if (!target_assoc) {
                    for (auto& kv : engine.assoc_array_map) {
                        if (kv.first.size() >= mem_name.size() &&
                            kv.first.substr(kv.first.size() - mem_name.size()) == mem_name) {
                            target_assoc = &kv.second;
                            break;
                        }
                    }
                }
                if (!target_assoc) {
                    if (expr_eval.get_context().has_active_frame()) {
                        LocalVar* local = expr_eval.get_context().lookup_local(mem_name);
                        if (local && local->is_associative_array) target_assoc = &local->assoc_array_data;
                    }
                    if (!target_assoc && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(mem_name);
                            if (local && local->is_associative_array) {
                                target_assoc = &local->assoc_array_data;
                                break;
                            }
                        }
                    }
                }
            }

            if (!target_mem && !target_assoc) return;

            std::ifstream ifs(filename);
            if (!ifs.is_open()) {
                for (const auto& sp : engine.source_search_paths) {
                    std::string alt = sp + "/" + filename;
                    ifs.open(alt);
                    if (ifs.is_open()) {
                        filename = alt;
                        break;
                    }
                }
            }
            if (!ifs.is_open()) return;

            int64_t start_addr = target_mem ? target_mem->start_idx : 0;
            int64_t cur_addr = start_addr;
            uint32_t word_w = target_mem ? target_mem->word_width : target_assoc->val_width;
            std::string token;
            while (ifs >> token) {
                if (token.rfind("//", 0) == 0) {
                    std::string dummy;
                    std::getline(ifs, dummy);
                    continue;
                }
                if (token.rfind("/*", 0) == 0) {
                    while (token.find("*/") == std::string::npos && (ifs >> token)) {}
                    continue;
                }
                if (token.front() == '@') {
                    std::string addr_hex = token.substr(1);
                    cur_addr = std::stoull(addr_hex, nullptr, 16);
                    continue;
                }
                uint64_t aval = 0;
                uint64_t bval = 0;
                int bits_per_digit = is_hex ? 4 : 1;
                for (char ch : token) {
                    if (ch == '_') continue;
                    aval <<= bits_per_digit;
                    bval <<= bits_per_digit;
                    if (ch == 'x' || ch == 'X') {
                        aval |= (bits_per_digit == 4 ? 0xF : 1);
                        bval |= (bits_per_digit == 4 ? 0xF : 1);
                    } else if (ch == 'z' || ch == 'Z' || ch == '?') {
                        bval |= (bits_per_digit == 4 ? 0xF : 1);
                    } else {
                        int d = 0;
                        if (ch >= '0' && ch <= '9') d = ch - '0';
                        else if (ch >= 'a' && ch <= 'f') d = 10 + (ch - 'a');
                        else if (ch >= 'A' && ch <= 'F') d = 10 + (ch - 'A');
                        aval |= (d & ((1 << bits_per_digit) - 1));
                    }
                }
                LogicVal word_val(word_w, aval, bval);
                if (target_mem) {
                    target_mem->set_word(cur_addr++, word_val);
                } else if (target_assoc) {
                    target_assoc->elements[target_assoc->mask_key((uint64_t)cur_addr++)] = word_val;
                }
            }
            return;
        }

        if (tcall->task_name == "$fwrite" || tcall->task_name == "$fdisplay") {
            if (tcall->args.empty()) return;
            LogicVal fd_val = eval_expr(tcall->args[0].get(), bp.scope);
            int fd = (int)fd_val.aval;
            bool is_fdisp = (tcall->task_name == "$fdisplay");
            
            std::ostream* out_stream = nullptr;
            if (fd == 1) {
                out_stream = &std::cout;
            }
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.stream) {
                out_stream = it->second.stream.get();
            }

            std::string fmt = "";
            size_t arg_start = 1;
            if (tcall->args.size() > 1) {
                LogicVal fmt_val = eval_expr(tcall->args[1].get(), bp.scope);
                if (fmt_val.is_string) {
                    fmt = fmt_val.str_val;
                    arg_start = 2;
                }
            }

            std::vector<LogicVal> arg_vals;
            for (size_t i = arg_start; i < tcall->args.size(); ++i) {
                arg_vals.push_back(eval_expr(tcall->args[i].get(), bp.scope));
            }

            std::string out_str = expr_eval.format_systemverilog_string(fmt, arg_vals, engine.get_sim_time());
            if (is_fdisp) out_str += "\n";

            if (AsyncTraceBuffer::instance().is_running()) {
                AsyncTraceBuffer::instance().log_string(fd, out_str);
                AsyncTraceBuffer::instance().flush();
            } else {
                auto it = engine.open_files.find(fd);
                if (it != engine.open_files.end() && it->second.fp) {
                    std::fputs(out_str.c_str(), it->second.fp);
                    std::fflush(it->second.fp);
                } else if (out_stream) {
                    *out_stream << out_str;
                    out_stream->flush();
                }
            }
            return;
        }

        if (tcall->task_name == "$swrite" || tcall->task_name == "$swriteb" ||
            tcall->task_name == "$swriteo" || tcall->task_name == "$swriteh") {
            if (tcall->args.empty() || !tcall->args[0]) return;
            std::string fmt = "";
            size_t arg_start = 1;
            if (tcall->args.size() > 1 && tcall->args[1]) {
                LogicVal fmt_val = eval_expr(tcall->args[1].get(), bp.scope);
                if (fmt_val.is_string) {
                    fmt = fmt_val.str_val;
                    arg_start = 2;
                }
            }

            std::vector<LogicVal> arg_vals;
            for (size_t i = arg_start; i < tcall->args.size(); ++i) {
                if (tcall->args[i]) {
                    arg_vals.push_back(eval_expr(tcall->args[i].get(), bp.scope));
                }
            }

            std::string out_str = expr_eval.format_systemverilog_string(fmt, arg_vals, engine.get_sim_time());
            LogicVal res = LogicVal::make_string(out_str);
            expr_eval.writeback_lvalue(tcall->args[0].get(), res, bp.scope);
            return;
        }

        if (tcall->task_name == "$fflush") {
            if (AsyncTraceBuffer::instance().is_running()) {
                AsyncTraceBuffer::instance().flush();
            }
            if (!tcall->args.empty()) {
                LogicVal fd_val = eval_expr(tcall->args[0].get(), bp.scope);
                int fd = (int)fd_val.aval;
                auto it = engine.open_files.find(fd);
                if (it != engine.open_files.end()) {
                    if (it->second.fp) std::fflush(it->second.fp);
                    if (it->second.stream) it->second.stream->flush();
                }
                std::cout.flush();
            } else {
                std::cout.flush();
            }
            return;
        }

        if (tcall->task_name == "$fclose") {
            if (!tcall->args.empty()) {
                LogicVal fd_val = eval_expr(tcall->args[0].get(), bp.scope);
                int fd = (int)fd_val.aval;
                AsyncTraceBuffer::instance().unregister_fd(fd);
                auto it = engine.open_files.find(fd);
                if (it != engine.open_files.end()) {
                    if (it->second.fp) {
                        std::fclose(it->second.fp);
                        it->second.fp = nullptr;
                    }
                    if (it->second.stream) it->second.stream->close();
                    engine.open_files.erase(it);
                }
            }
            return;
        }

        if (tcall->task_name == "$fseek") {
            if (tcall->args.size() >= 3) {
                LogicVal fd_val = eval_expr(tcall->args[0].get(), bp.scope);
                LogicVal off_val = eval_expr(tcall->args[1].get(), bp.scope);
                LogicVal op_val = eval_expr(tcall->args[2].get(), bp.scope);
                int fd = (int)fd_val.aval;
                long offset = (long)off_val.to_signed();
                int op_arg = (int)op_val.aval;
                int op = SEEK_SET;
                if (op_arg == 1) op = SEEK_CUR;
                else if (op_arg == 2) op = SEEK_END;
                auto it = engine.open_files.find(fd);
                if (it != engine.open_files.end() && it->second.fp) {
                    std::fseek(it->second.fp, offset, op);
                }
            }
            return;
        }

        if (tcall->task_name == "$rewind") {
            if (!tcall->args.empty()) {
                LogicVal fd_val = eval_expr(tcall->args[0].get(), bp.scope);
                int fd = (int)fd_val.aval;
                auto it = engine.open_files.find(fd);
                if (it != engine.open_files.end() && it->second.fp) {
                    std::rewind(it->second.fp);
                }
            }
            return;
        }

        if (tcall->task_name == "$sscanf") {
            expr_eval.eval_sscanf(tcall->args, bp.scope);
            return;
        }

        if (tcall->task_name == "$fscanf") {
            expr_eval.eval_fscanf(tcall->args, bp.scope);
            return;
        }

        auto dot = tname.rfind('.');
        if (dot != std::string::npos) {
            std::string var_name = tname.substr(0, dot);
            std::string method = tname.substr(dot + 1);

            if (method == "putc") {
                LocalVar* local_target = nullptr;
                size_t net_target_id = (size_t)-1;
                LogicVal str_val;
                bool found_target = false;

                if (expr_eval.get_context().has_active_frame()) {
                    local_target = expr_eval.get_context().lookup_local(var_name);
                    if (local_target) {
                        str_val = local_target->value;
                        found_target = true;
                    }
                }
                if (!found_target && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* lv = it->local_frame.get_var(var_name);
                        if (lv) {
                            local_target = lv;
                            str_val = lv->value;
                            found_target = true;
                            break;
                        }
                    }
                }
                if (!found_target) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1) {
                        net_target_id = nid;
                        str_val = engine.netlist[nid].value;
                        found_target = true;
                    }
                }
                if (!found_target && expr_eval.get_current_this() && expr_eval.get_current_this()->has_property(var_name)) {
                    str_val = expr_eval.get_current_this()->get_property(var_name);
                    found_target = true;
                }
                if (found_target && tcall->args.size() >= 2) {
                    LogicVal iv = eval_expr(tcall->args[0].get(), bp.scope);
                    LogicVal cv = eval_expr(tcall->args[1].get(), bp.scope);
                    int idx = (int)iv.to_signed();
                    if (idx >= 0 && idx < (int)str_val.str_val.size()) {
                        str_val.str_val[idx] = (char)(cv.aval & 0xFF);
                        if (local_target) {
                            local_target->value = str_val;
                        } else if (net_target_id != (size_t)-1) {
                            engine.netlist[net_target_id].set(str_val);
                        } else if (expr_eval.get_current_this()) {
                            expr_eval.get_current_this()->set_property(var_name, str_val);
                        }
                    }
                }
                return;
            }
            if (method == "delete") {
                DynamicArrayObject* da = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_dynamic_array) da = &local->dyn_array_data;
                }
                if (!da && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                    }
                }
                if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(var_name)) {
                    da = expr_eval.get_current_this()->get_dynamic_array(var_name);
                }
                if (!da) da = engine.get_dynamic_array(var_name, bp.scope);
                if (da) {
                    da->delete_all();
                    return;
                }

                QueueObject* q = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_queue) q = &local->queue_data;
                }
                if (!q && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_queue) { q = &local->queue_data; break; }
                    }
                }
                if (!q) q = engine.get_queue(var_name, bp.scope);
                if (q) {
                    if (tcall->args.empty()) {
                        q->delete_all();
                    } else {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->delete_at(idx);
                        }
                    }
                    return;
                }

                AssociativeArrayObject* assoc = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_associative_array) assoc = &local->assoc_array_data;
                }
                if (!assoc && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                    }
                }
                if (!assoc) assoc = engine.get_assoc_array(var_name, bp.scope);
                if (assoc) {
                    if (tcall->args.empty()) {
                        assoc->delete_all();
                    } else {
                        LogicVal k = eval_expr(tcall->args[0].get(), bp.scope);
                        if (assoc->is_string_key) {
                            assoc->delete_key(k.str_val);
                        } else {
                            uint64_t key = k.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                key &= ((1ULL << assoc->key_width) - 1);
                            }
                            assoc->delete_key(key);
                        }
                    }
                    return;
                }
            }

            if (method == "len" || method == "getc" || method == "toupper" || method == "tolower" ||
                method == "compare" || method == "icompare" || method == "substr" || method == "atoi" ||
                method == "atohex" || method == "atooct" || method == "atobin" || method == "atoreal") {
                return;
            }

            if (engine.is_semaphore(var_name, bp.scope)) {
                uint64_t handle_id = engine.get_semaphore_handle_id(var_name, bp.scope, &bp, &expr_eval.get_context());
                auto sobj = engine.get_semaphore(handle_id);
                if (sobj) {
                    int count = 1;
                    if (!tcall->args.empty()) {
                        LogicVal kval = expr_eval.eval(tcall->args[0].get(), bp.scope);
                        count = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    if (method == "get") {
                        if (sobj->keys >= count && sobj->waiting_threads.empty()) {
                            sobj->keys -= count;
                        } else {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.keys_requested = count;
                            sobj->waiting_threads.push_back(wt);
                        }
                        return;
                    }
                    if (method == "put") {
                        sobj->keys += count;
                        while (!sobj->waiting_threads.empty()) {
                            auto front = sobj->waiting_threads.front();
                            if (sobj->keys >= front.keys_requested) {
                                sobj->keys -= front.keys_requested;
                                sobj->waiting_threads.pop_front();
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            } else {
                                break;
                            }
                        }
                        return;
                    }
                    if (method == "try_get") {
                        if (sobj->keys >= count) {
                            sobj->keys -= count;
                        }
                        return;
                    }
                }
                return;
            }

            if (engine.is_mailbox(var_name, bp.scope)) {
                uint64_t handle_id = engine.get_mailbox_handle_id(var_name, bp.scope, &bp, &expr_eval.get_context());
                auto mobj = engine.get_mailbox(handle_id);
                if (mobj) {
                    if (method == "put") {
                        LogicVal msg = expr_eval.eval(tcall->args[0].get(), bp.scope);
                        if (mobj->bound > 0 && mobj->queue.size() >= (size_t)mobj->bound) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.val_to_put = msg;
                            wt.is_put = true;
                            mobj->waiting_put_threads.push_back(wt);
                        } else {
                            if (!mobj->waiting_get_threads.empty()) {
                                auto front = mobj->waiting_get_threads.front();
                                mobj->waiting_get_threads.pop_front();
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    write_variable(front.dest_var_name, msg, wake_bp);
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            } else {
                                mobj->queue.push_back(msg);
                            }
                        }
                        return;
                    }
                    if (method == "get") {
                        std::string dest_var = "";
                        if (!tcall->args.empty()) {
                            if (auto id_node = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                                dest_var = id_node->name;
                            }
                        }
                        if (mobj->queue.empty()) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.dest_var_name = dest_var;
                            wt.is_put = false;
                            mobj->waiting_get_threads.push_back(wt);
                        } else {
                            LogicVal msg = mobj->queue.front();
                            mobj->queue.pop_front();
                            if (!dest_var.empty()) {
                                write_variable(dest_var, msg, bp);
                            }
                            if (!mobj->waiting_put_threads.empty()) {
                                auto front = mobj->waiting_put_threads.front();
                                mobj->waiting_put_threads.pop_front();
                                mobj->queue.push_back(front.val_to_put);
                                size_t wpid = front.pid;
                                if (wpid < engine.processes.size()) {
                                    auto& wake_bp = engine.processes[wpid];
                                    wake_bp.is_waiting_sync = false;
                                    if (!wake_bp.call_stack.empty()) {
                                        wake_bp.call_stack.back().pc++;
                                    } else {
                                        wake_bp.pc++;
                                    }
                                    engine.scheduler.step_process(wpid);
                                }
                            }
                        }
                        return;
                    }
                    if (method == "peek") {
                        std::string dest_var = "";
                        if (!tcall->args.empty()) {
                            if (auto id_node = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                                dest_var = id_node->name;
                            }
                        }
                        if (mobj->queue.empty()) {
                            bp.is_waiting_sync = true;
                            WaitingThread wt;
                            wt.pid = bp.pid;
                            wt.dest_var_name = dest_var;
                            wt.is_put = false;
                            mobj->waiting_get_threads.push_back(wt);
                        } else {
                            LogicVal msg = mobj->queue.front();
                            if (!dest_var.empty()) {
                                write_variable(dest_var, msg, bp);
                            }
                        }
                        return;
                    }
                }
                return;
            }

            ClassObject* cl_obj = nullptr;
            if (var_name == "this" || var_name == "super") {
                cl_obj = expr_eval.get_current_this();
            } else {
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                        local->is_class_handle = true;
                        local->class_type_name = local->type_name;
                        cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                }
                if (!cl_obj && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                            local->is_class_handle = true;
                            local->class_type_name = local->type_name;
                            cl_obj = engine.get_class_object(local->value.aval).get();
                            break;
                        }
                    }
                }
                if (!cl_obj) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                        cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                    }
                }
                if (!cl_obj && var_name.find('.') != std::string::npos) {
                    size_t last_dot = var_name.rfind('.');
                    std::string base_path = var_name.substr(0, last_dot);
                    std::string prop = var_name.substr(last_dot + 1);
                    MemberAccessNode sub_man(base_path, prop);
                    LogicVal handle_val = expr_eval.eval(&sub_man, bp.scope);
                    if (!handle_val.is_unknown() && handle_val.aval != 0) {
                        cl_obj = engine.get_class_object(handle_val.aval).get();
                    }
                }
            }
            CovergroupInstance* cg_inst = nullptr;
            if (!cl_obj) {
                uint64_t handle_id = 0;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_covergroup_handle) {
                        handle_id = local->value.aval;
                    }
                }
                if (handle_id == 0 && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_covergroup_handle) {
                            handle_id = local->value.aval;
                            break;
                        }
                    }
                }
                if (handle_id == 0) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                        handle_id = engine.netlist[nid].value.aval;
                    }
                }
                if (handle_id != 0) {
                    cg_inst = engine.get_covergroup_instance(handle_id).get();
                }
            }
            if (cg_inst) {
                if (method == "sample") {
                    cg_inst->sample([&](ExpressionNode* e, const std::string& sc) {
                        return expr_eval.eval(e, sc.empty() ? bp.scope : sc);
                    });
                    return;
                }
            }
            std::string static_type = "";
            if (cl_obj && var_name == "this") static_type = cl_obj->class_type_name;
            else {
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                    if (local && local->is_class_handle) static_type = !local->class_type_name.empty() ? local->class_type_name : local->type_name;
                }
                if (static_type.empty() && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_class_handle) { static_type = !local->class_type_name.empty() ? local->class_type_name : local->type_name; break; }
                    }
                }
                if (static_type.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                        static_type = engine.get_class_type(var_name, bp.scope);
                    }
                }
                if (static_type.empty()) {
                    static_type = engine.get_class_type(var_name, bp.scope);
                }
            }
            const ClassNode* static_def = !static_type.empty() ? engine.get_class_def(static_type) : (cl_obj ? cl_obj->class_def : nullptr);

            if (cl_obj) {
                if (method == "srandom") {
                    uint32_t seed = 0;
                    if (!tcall->args.empty()) {
                        seed = static_cast<uint32_t>(expr_eval.eval(tcall->args[0].get(), bp.scope).aval);
                    }
                    cl_obj->srandom(seed);
                    return;
                }
                if (method == "randomize") {
                    std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                    engine.solver.solve(cl_obj, dummy_inline, bp.scope, [&](ExpressionNode* e) {
                        return expr_eval.eval(e, bp.scope);
                    });
                    return;
                }
                if (var_name == "super" && method == "new") {
                    const ClassNode* cur_class = expr_eval.get_current_class_def();
                    if (!cur_class) cur_class = cl_obj->class_def;
                    FunctionNode* base_ctor = (cur_class && cur_class->base_class) ?
                                              cur_class->base_class->get_constructor() : nullptr;
                    if (base_ctor) {
                        std::vector<LogicVal> arg_vals;
                        for (auto& a : tcall->args) {
                            arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                        }
                        LogicVal dummy;
                        expr_eval.eval_class_method(cl_obj, base_ctor, arg_vals, dummy);
                    }
                    return;
                }
            }

            if (cl_obj || static_def) {
                TaskNode* task_node = nullptr;
                FunctionNode* func_node = nullptr;
                if (var_name == "super") {
                    const ClassNode* cur_class = expr_eval.get_current_class_def();
                    if (!cur_class && cl_obj) cur_class = cl_obj->class_def;
                    if (cur_class && cur_class->base_class) {
                        task_node = cur_class->base_class->find_task(method);
                        if (!task_node) func_node = cur_class->base_class->find_function(method);
                    }
                } else {
                    bool is_virt = false;
                    if (static_def) is_virt = static_def->is_method_virtual(method);
                    else if (cl_obj && cl_obj->class_def) is_virt = cl_obj->class_def->is_method_virtual(method);

                    if (is_virt && cl_obj && cl_obj->class_def) {
                        task_node = cl_obj->class_def->dispatch_task(method);
                        if (!task_node) func_node = cl_obj->class_def->dispatch_function(method);
                    } else if (static_def) {
                        task_node = static_def->find_task(method);
                        if (!task_node) func_node = static_def->find_function(method);
                    } else if (cl_obj && cl_obj->class_def) {
                        task_node = cl_obj->class_def->find_task(method);
                        if (!task_node) func_node = cl_obj->class_def->find_function(method);
                    }
                }

                if (task_node) {
                    ClassObject* prev_this = expr_eval.get_current_this();
                    expr_eval.set_current_this(cl_obj);
                    std::vector<LogicVal> evaluated_args;
                    size_t n_ports = task_node->ports.size();
                    size_t max_args = std::max(n_ports, tcall->args.size());
                    for (size_t i = 0; i < max_args; ++i) {
                        if (i < tcall->args.size() && tcall->args[i]) {
                            evaluated_args.push_back(eval_expr(tcall->args[i].get(), bp.scope));
                        } else if (i < n_ports && task_node->ports[i].default_value) {
                            evaluated_args.push_back(eval_expr(task_node->ports[i].default_value.get(), bp.scope));
                        } else {
                            evaluated_args.push_back(LogicVal::make_x(i < n_ports && task_node->ports[i].width > 0 ? task_node->ports[i].width : 32));
                        }
                    }
                    std::string class_type = cl_obj ? cl_obj->class_type_name : static_type;
                    std::string frame_name = class_type + "::" + task_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    std::vector<std::pair<std::string, std::string>> output_bindings;
                    for (size_t i = 0; i < task_node->ports.size(); ++i) {
                        const auto& p = task_node->ports[i];
                        uint32_t w = 32;
                        if (p.msb_expr && p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(p.name, w, p.is_signed, p.type_name);
                        if (p.type_name == "string") {
                            LocalVar* lv = expr_eval.get_context().lookup_local(p.name);
                            if (lv) lv->value = LogicVal::make_string("");
                        }
                        if (i < evaluated_args.size()) {
                            expr_eval.get_context().set_local_value(p.name, evaluated_args[i]);
                        }
                        if (p.direction == "output" || p.direction == "inout") {
                            if (i < tcall->args.size() && tcall->args[i]) {
                                if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[i].get())) {
                                    output_bindings.push_back({p.name, id->name});
                                }
                            }
                        }
                    }
                    const ClassNode* prev_cd_m = expr_eval.get_current_class_def();
                    expr_eval.set_current_class_def(cl_obj ? cl_obj->class_def : static_def);
                    std::string saved_scope = bp.scope;
                    if (bp.scope.empty()) bp.scope = class_type;

                    for (auto& s : task_node->get_body()) {
                        if (has_returned(bp)) break;
                        execute_statement(s.get(), bp);
                        if (has_returned(bp)) break;
                    }

                    bp.scope = saved_scope;
                    expr_eval.set_current_class_def(prev_cd_m);
                    std::vector<std::pair<std::string, LogicVal>> output_vals;
                    for (const auto& binding : output_bindings) {
                        LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(binding.first) : nullptr;
                        if (lv) {
                            output_vals.push_back({binding.second, lv->value});
                        }
                    }
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_this(prev_this);
                    for (const auto& out : output_vals) {
                        write_variable(out.first, out.second, bp);
                    }
                    return;
                }
                if (func_node) {
                    ClassObject* prev_this = expr_eval.get_current_this();
                    expr_eval.set_current_this(cl_obj);
                    std::vector<LogicVal> evaluated_args;
                    size_t n_inputs = func_node->inputs.size();
                    size_t max_args = std::max(n_inputs, tcall->args.size());
                    for (size_t i = 0; i < max_args; ++i) {
                        if (i < tcall->args.size() && tcall->args[i]) {
                            evaluated_args.push_back(eval_expr(tcall->args[i].get(), bp.scope));
                        } else if (i < n_inputs && func_node->inputs[i].default_value) {
                            evaluated_args.push_back(eval_expr(func_node->inputs[i].default_value.get(), bp.scope));
                        } else {
                            evaluated_args.push_back(LogicVal::make_x(i < n_inputs && func_node->inputs[i].width > 0 ? func_node->inputs[i].width : 32));
                        }
                    }
                    std::string class_type = cl_obj ? cl_obj->class_type_name : static_type;
                    std::string frame_name = class_type + "::" + func_node->name + "__call";
                    expr_eval.get_context().push_frame(frame_name);
                    if (expr_eval.get_context().current_frame()) {
                        expr_eval.get_context().current_frame()->func_return_name = func_node->name;
                    }
                    expr_eval.get_context().declare_local(func_node->name, func_node->return_width, func_node->return_signed, func_node->return_type_name);

                    std::vector<std::pair<std::string, std::string>> output_bindings;
                    for (size_t i = 0; i < func_node->inputs.size(); ++i) {
                        const auto& in_p = func_node->inputs[i];
                        uint32_t w = 32;
                        if (in_p.msb_expr && in_p.lsb_expr) {
                            auto msb_n = dynamic_cast<NumberNode*>(in_p.msb_expr.get());
                            auto lsb_n = dynamic_cast<NumberNode*>(in_p.lsb_expr.get());
                            if (msb_n && lsb_n) {
                                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                            }
                        }
                        expr_eval.get_context().declare_local(in_p.name, w, in_p.is_signed, in_p.type_name);
                        if (in_p.type_name == "string") {
                            LocalVar* lv = expr_eval.get_context().lookup_local(in_p.name);
                            if (lv) lv->value = LogicVal::make_string("");
                        }
                        if (i < evaluated_args.size()) {
                            expr_eval.get_context().set_local_value(in_p.name, evaluated_args[i]);
                        }
                        if (in_p.direction == "output" || in_p.direction == "inout") {
                            if (i < tcall->args.size() && tcall->args[i]) {
                                if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[i].get())) {
                                    output_bindings.push_back({in_p.name, id->name});
                                }
                            }
                        }
                    }

                    BoundProcess* prev_bp = expr_eval.get_current_process();
                    BoundProcess call_bp{frame_name, nullptr, 0, false};
                    call_bp.scope = !bp.scope.empty() ? bp.scope : class_type;
                    expr_eval.set_current_process(&call_bp);
                    for (auto& s : func_node->get_body()) {
                        if (has_returned(call_bp)) break;
                        execute_statement(s.get(), call_bp);
                        if (has_returned(call_bp)) break;
                    }
                    expr_eval.set_current_process(prev_bp);

                    std::vector<std::pair<std::string, LogicVal>> output_vals;
                    for (const auto& binding : output_bindings) {
                        LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(binding.first) : nullptr;
                        if (lv) {
                            output_vals.push_back({binding.second, lv->value});
                        }
                    }
                    expr_eval.get_context().pop_frame();
                    expr_eval.set_current_this(prev_this);

                    for (const auto& out : output_vals) {
                        write_variable(out.first, out.second, bp);
                    }
                    return;
                }
            }
            QueueObject* q = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) {
                        q = &local->queue_data;
                        break;
                    }
                }
            }
            if (!q) {
                q = engine.get_queue(var_name, bp.scope);
            }
            if (!q && var_name.find('.') != std::string::npos) {
                size_t sdot = var_name.rfind('.');
                std::string obj_n = var_name.substr(0, sdot);
                std::string prop_n = var_name.substr(sdot + 1);
                ClassObject* cl_obj = nullptr;
                if (obj_n == "this" || obj_n == "super") {
                    cl_obj = expr_eval.get_current_this();
                } else {
                    if (expr_eval.get_context().has_active_frame()) {
                        LocalVar* local = expr_eval.get_context().lookup_local(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(obj_n);
                            if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(bp.scope, obj_n);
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
            if (q) {
                if (method == "push_back") {
                    if (!tcall->args.empty()) {
                        LogicVal val = eval_expr(tcall->args[0].get(), bp.scope);
                        q->push_back(val);
                    }
                    return;
                } else if (method == "push_front") {
                    if (!tcall->args.empty()) {
                        LogicVal val = eval_expr(tcall->args[0].get(), bp.scope);
                        q->push_front(val);
                    }
                    return;
                } else if (method == "pop_front") {
                    q->pop_front();
                    return;
                } else if (method == "pop_back") {
                    q->pop_back();
                    return;
                } else if (method == "insert") {
                    if (tcall->args.size() >= 2) {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        LogicVal item_v = eval_expr(tcall->args[1].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->insert(idx, item_v);
                        }
                    }
                    return;
                } else if (method == "delete") {
                    if (tcall->args.empty()) {
                        q->delete_all();
                    } else {
                        LogicVal idx_v = eval_expr(tcall->args[0].get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                            q->delete_at(idx);
                        }
                    }
                    return;
                } else if (method == "reverse") {
                    std::reverse(q->elements.begin(), q->elements.end());
                    return;
                } else if (method == "sort" || method == "rsort") {
                    std::string iter_name = "item";
                    if (!tcall->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                            iter_name = id->name;
                        }
                    }
                    auto eval_elem_key = [&](const LogicVal& elem, size_t idx) -> LogicVal {
                        if (!tcall->with_expr) return elem;
                        expr_eval.get_context().push_frame("with_frame");
                        expr_eval.get_context().declare_local(iter_name, elem.width, elem.is_signed);
                        expr_eval.get_context().set_local_value(iter_name, elem);
                        expr_eval.get_context().declare_local(iter_name + ".index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local(iter_name + "_index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local("index", 32, false);
                        expr_eval.get_context().set_local_value("index", LogicVal::make_known(32, (uint64_t)idx));
                        LogicVal key = expr_eval.eval(tcall->with_expr.get(), bp.scope);
                        expr_eval.get_context().pop_frame();
                        return key;
                    };
                    std::vector<std::pair<LogicVal, size_t>> tagged(q->elements.size());
                    for (size_t i = 0; i < q->elements.size(); ++i) {
                        tagged[i] = {eval_elem_key(q->elements[i], i), i};
                    }
                    std::stable_sort(tagged.begin(), tagged.end(), [&](const auto& a, const auto& b) {
                        bool less = false;
                        if (a.first.is_string && b.first.is_string) less = (a.first.str_val < b.first.str_val);
                        else if (a.first.is_signed && b.first.is_signed) less = ((int64_t)a.first.to_signed() < (int64_t)b.first.to_signed());
                        else less = (a.first.aval < b.first.aval);
                        return (method == "rsort") ? (!less && !(a.first == b.first)) : less;
                    });
                    std::deque<LogicVal> sorted_elems(q->elements.size());
                    for (size_t i = 0; i < q->elements.size(); ++i) {
                        sorted_elems[i] = q->elements[tagged[i].second];
                    }
                    q->elements = std::move(sorted_elems);
                    return;
                }
            }
            DynamicArrayObject* da = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) {
                        da = &local->dyn_array_data;
                        break;
                    }
                }
            }
            if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(var_name)) {
                da = expr_eval.get_current_this()->get_dynamic_array(var_name);
            }
            if (!da) {
                da = engine.get_dynamic_array(var_name, bp.scope);
            }
            if (da) {
                if (method == "delete") {
                    da->delete_all();
                    return;
                } else if (method == "reverse") {
                    std::reverse(da->elements.begin(), da->elements.end());
                    return;
                } else if (method == "sort" || method == "rsort") {
                    std::string iter_name = "item";
                    if (!tcall->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(tcall->args[0].get())) {
                            iter_name = id->name;
                        }
                    }
                    auto eval_elem_key = [&](const LogicVal& elem, size_t idx) -> LogicVal {
                        if (!tcall->with_expr) return elem;
                        expr_eval.get_context().push_frame("with_frame");
                        expr_eval.get_context().declare_local(iter_name, elem.width, elem.is_signed);
                        expr_eval.get_context().set_local_value(iter_name, elem);
                        expr_eval.get_context().declare_local(iter_name + ".index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + ".index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local(iter_name + "_index", 32, false);
                        expr_eval.get_context().set_local_value(iter_name + "_index", LogicVal::make_known(32, (uint64_t)idx));
                        expr_eval.get_context().declare_local("index", 32, false);
                        expr_eval.get_context().set_local_value("index", LogicVal::make_known(32, (uint64_t)idx));
                        LogicVal key = expr_eval.eval(tcall->with_expr.get(), bp.scope);
                        expr_eval.get_context().pop_frame();
                        return key;
                    };
                    std::vector<std::pair<LogicVal, size_t>> tagged(da->elements.size());
                    for (size_t i = 0; i < da->elements.size(); ++i) {
                        tagged[i] = {eval_elem_key(da->elements[i], i), i};
                    }
                    std::stable_sort(tagged.begin(), tagged.end(), [&](const auto& a, const auto& b) {
                        bool less = false;
                        if (a.first.is_string && b.first.is_string) less = (a.first.str_val < b.first.str_val);
                        else if (a.first.is_signed && b.first.is_signed) less = ((int64_t)a.first.to_signed() < (int64_t)b.first.to_signed());
                        else less = (a.first.aval < b.first.aval);
                        return (method == "rsort") ? (!less && !(a.first == b.first)) : less;
                    });
                    std::vector<LogicVal> sorted_elems(da->elements.size());
                    for (size_t i = 0; i < da->elements.size(); ++i) {
                        sorted_elems[i] = da->elements[tagged[i].second];
                    }
                    da->elements = std::move(sorted_elems);
                    return;
                }
            }
            AssociativeArrayObject* assoc = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                LocalVar* local = expr_eval.get_context().lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) {
                        assoc = &local->assoc_array_data;
                        break;
                    }
                }
            }
            if (!assoc) {
                assoc = engine.get_assoc_array(var_name, bp.scope);
            }
            if (assoc) {
                auto write_tcall_arg = [&](ExpressionNode* arg_expr, const LogicVal& val) {
                    if (auto id = dynamic_cast<IdentifierNode*>(arg_expr)) {
                        bool written = false;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* lv = expr_eval.get_context().lookup_local(id->name);
                            if (lv) {
                                lv->value = val.is_string ? val : LogicOps::cast_width(val, lv->width, lv->is_signed);
                                written = true;
                            }
                        }
                        if (!written && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* lv = it->local_frame.get_var(id->name);
                                if (lv) {
                                    lv->value = val.is_string ? val : LogicOps::cast_width(val, lv->width, lv->is_signed);
                                    written = true;
                                    break;
                                }
                            }
                        }
                        if (!written) {
                            size_t net_id = engine.get_net_id(bp.scope, id->name);
                            if (net_id != (size_t)-1) {
                                LogicVal casted = (val.is_string || engine.netlist[net_id].type_name == "string")
                                    ? val : LogicOps::cast_width(val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                engine.netlist[net_id].set(casted);
                            }
                        }
                    }
                };

                if (method == "delete") {
                    if (tcall->args.empty()) {
                        assoc->delete_all();
                    } else {
                        LogicVal k = eval_expr(tcall->args[0].get(), bp.scope);
                        if (assoc->is_string_key) {
                            assoc->delete_key(k.str_val);
                        } else {
                            uint64_t key = k.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                key &= ((1ULL << assoc->key_width) - 1);
                            }
                            assoc->delete_key(key);
                        }
                    }
                    return;
                } else if (method == "first" || method == "last") {
                    if (assoc->is_string_key) {
                        std::string out_k;
                        bool ok = (method == "first") ? assoc->first(out_k) : assoc->last(out_k);
                        if (ok && !tcall->args.empty()) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = out_k;
                            write_tcall_arg(tcall->args[0].get(), sv);
                        }
                    } else {
                        uint64_t out_k = 0;
                        bool ok = (method == "first") ? assoc->first(out_k) : assoc->last(out_k);
                        if (ok && !tcall->args.empty()) {
                            write_tcall_arg(tcall->args[0].get(), LogicVal(64, out_k, 0));
                        }
                    }
                    return;
                } else if (method == "next" || method == "prev") {
                    if (assoc->is_string_key) {
                        std::string in_out_k;
                        if (!tcall->args.empty()) {
                            LogicVal k_val = eval_expr(tcall->args[0].get(), bp.scope);
                            in_out_k = k_val.str_val;
                        }
                        bool ok = (method == "next") ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                        if (ok && !tcall->args.empty()) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = in_out_k;
                            write_tcall_arg(tcall->args[0].get(), sv);
                        }
                    } else {
                        uint64_t in_out_k = 0;
                        if (!tcall->args.empty()) {
                            LogicVal k_val = eval_expr(tcall->args[0].get(), bp.scope);
                            in_out_k = k_val.aval;
                            if (assoc->key_width < 64 && assoc->key_width > 0) {
                                in_out_k &= ((1ULL << assoc->key_width) - 1);
                            }
                        }
                        bool ok = (method == "next") ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                        if (ok && !tcall->args.empty()) {
                            write_tcall_arg(tcall->args[0].get(), LogicVal(64, in_out_k, 0));
                        }
                    }
                    return;
                }
            }
        }

        if (tname == "srandom") {
            ClassObject* cl_obj = expr_eval.get_current_this();
            if (cl_obj) {
                uint32_t seed = 0;
                if (!tcall->args.empty()) {
                    seed = static_cast<uint32_t>(expr_eval.eval(tcall->args[0].get(), bp.scope).aval);
                }
                cl_obj->srandom(seed);
                return;
            }
        }

        std::string scoped_tname = bp.scope.empty() ? tcall->task_name : (bp.scope + "." + tcall->task_name);
        DpiImportNode* dpi_node = nullptr;
        if (engine.dpi_import_map.find(scoped_tname) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(scoped_tname);
        } else if (engine.dpi_import_map.find(tcall->task_name) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(tcall->task_name);
        }
        if (dpi_node) {
            expr_eval.eval_dpi_call(dpi_node, tcall->args, bp.scope);
            return;
        }

        ClassObject* active_cl_obj = (!bp.call_stack.empty() && bp.call_stack.back().this_obj) ?
                                     bp.call_stack.back().this_obj : expr_eval.get_current_this();
        if (active_cl_obj && active_cl_obj->class_def) {
            FunctionNode* fn = active_cl_obj->class_def->dispatch_function(tcall->task_name);
            if (fn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : tcall->args) {
                    arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
                }
                LogicVal dummy_res;
                expr_eval.eval_class_method(active_cl_obj, fn, arg_vals, dummy_res);
                return;
            }
        }

        FunctionNode* standalone_fn = nullptr;
        for (const auto& pkg : bp.active_wildcard_imports) {
            std::string qname = pkg + "::" + tcall->task_name;
            if (engine.function_map.count(qname)) {
                standalone_fn = engine.function_map.at(qname);
                break;
            }
        }
        if (!standalone_fn) {
            for (const auto& kv : bp.active_explicit_imports) {
                if (kv.first == tcall->task_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        standalone_fn = engine.function_map.at(qname);
                        break;
                    }
                }
            }
        }
        if (!standalone_fn) {
            if (engine.function_map.find(scoped_tname) != engine.function_map.end()) {
                standalone_fn = engine.function_map.at(scoped_tname);
            } else if (engine.function_map.find(tcall->task_name) != engine.function_map.end()) {
                standalone_fn = engine.function_map.at(tcall->task_name);
            }
        }
        if (standalone_fn) {
            std::vector<LogicVal> arg_vals;
            for (auto& a : tcall->args) {
                arg_vals.push_back(expr_eval.eval(a.get(), bp.scope));
            }
            LogicVal dummy_res;
            expr_eval.eval_function(standalone_fn->name, arg_vals, dummy_res);
            return;
        }

        TaskNode* target_task = nullptr;
        for (const auto& pkg : bp.active_wildcard_imports) {
            std::string qname = pkg + "::" + tcall->task_name;
            if (engine.task_map.count(qname)) {
                target_task = engine.task_map.at(qname);
                break;
            }
        }
        if (!target_task) {
            for (const auto& kv : bp.active_explicit_imports) {
                if (kv.first == tcall->task_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.task_map.count(qname)) {
                        target_task = engine.task_map.at(qname);
                        break;
                    }
                }
            }
        }
        if (!target_task) {
            if (engine.task_map.find(scoped_tname) != engine.task_map.end()) {
                target_task = engine.task_map.at(scoped_tname);
            } else if (engine.task_map.find(tcall->task_name) != engine.task_map.end()) {
                target_task = engine.task_map.at(tcall->task_name);
            }
        }
        if (target_task) {
            const size_t num_formals = target_task->ports.size();
            struct ArgBinding {
                ExpressionNode* actual_expr = nullptr;
                bool is_passed = false;
            };
            std::vector<ArgBinding> bindings(num_formals);

            for (size_t i = 0; i < tcall->args.size(); ++i) {
                bool is_named = (i < tcall->arg_names.size() && !tcall->arg_names[i].empty());
                if (!is_named) {
                    if (i >= num_formals) {
                        throw std::runtime_error("[CAS-DTINPCIL] Too many positional arguments in subroutine call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5");
                    }
                    bindings[i].is_passed = true;
                    bindings[i].actual_expr = tcall->args[i].get();
                } else {
                    const std::string& port_name = tcall->arg_names[i];
                    int formal_idx = -1;
                    for (size_t k = 0; k < num_formals; ++k) {
                        if (target_task->ports[k].name == port_name) {
                            formal_idx = (int)k;
                            break;
                        }
                    }
                    if (formal_idx == -1) {
                        throw std::runtime_error("[CAS-DTINPCIL] Unrecognized formal argument name '" + port_name + "' in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    if (bindings[formal_idx].is_passed) {
                        throw std::runtime_error("[CAS-DTINPCIL] Duplicate binding for formal argument '" + port_name + "' in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    bindings[formal_idx].is_passed = true;
                    bindings[formal_idx].actual_expr = tcall->args[i].get();
                }
            }

            std::string frame_name = (bp.scope.empty() ? "" : (bp.scope + ".")) + target_task->name + "__call";
            expr_eval.get_context().push_frame(frame_name);

            std::vector<std::pair<std::string, std::string>> output_bindings;

            for (size_t i = 0; i < num_formals; ++i) {
                const auto& p = target_task->ports[i];
                uint32_t w = p.width > 0 ? p.width : ((p.type_name == "bit" || p.type_name == "logic" || p.type_name == "reg") ? 1 : (p.type_name == "byte" ? 8 : (p.type_name == "shortint" ? 16 : (p.type_name == "longint" ? 64 : 32))));
                if (p.msb_expr && p.lsb_expr) {
                    auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                    auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                    if (msb_n && lsb_n) {
                        w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                    }
                }
                expr_eval.get_context().declare_local(p.name, w, p.is_signed, p.type_name);
                LocalVar* callee_lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(p.name) : nullptr;
                if (callee_lv) {
                    callee_lv->type_name = p.type_name;
                    if (p.is_associative_array) {
                        callee_lv->is_associative_array = true;
                        bool is_2st = (p.type_name == "bit" || p.type_name == "int" || p.type_name == "byte" || p.type_name == "shortint" || p.type_name == "longint");
                        callee_lv->assoc_array_data = AssociativeArrayObject(p.name, w, p.is_signed, p.assoc_key_type, p.assoc_key_width, is_2st);
                    } else if (p.is_dynamic_array) {
                        callee_lv->is_dynamic_array = true;
                        callee_lv->dyn_array_data = DynamicArrayObject(p.name, w, p.is_signed);
                    } else if (p.is_queue) {
                        callee_lv->is_queue = true;
                        callee_lv->queue_data = QueueObject(p.name, w, p.is_signed);
                    } else if (!p.unpacked_dimensions.empty()) {
                        callee_lv->is_unpacked_array = true;
                        callee_lv->elem_width = w;
                        for (const auto& udim : p.unpacked_dimensions) {
                            int64_t b1 = 0, b2 = 0;
                            if (udim.left_expr) b1 = eval_expr(udim.left_expr.get(), bp.scope).to_signed();
                            if (udim.right_expr) b2 = eval_expr(udim.right_expr.get(), bp.scope).to_signed();
                            else { b2 = b1 > 0 ? (b1 - 1) : 0; b1 = 0; }
                            ArrayDimInfo info;
                            info.left = b1; info.right = b2; info.is_unpacked = true;
                            callee_lv->dimensions.push_back(info);
                        }
                        callee_lv->unpacked_dims = (uint32_t)callee_lv->dimensions.size();
                        uint32_t tot = 1;
                        for (const auto& d : callee_lv->dimensions) {
                            if (d.is_unpacked) tot *= (uint32_t)d.size();
                        }
                        callee_lv->array_size = tot;
                        callee_lv->arr_start_idx = callee_lv->dimensions.empty() ? 0 : std::min(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                        callee_lv->arr_end_idx = callee_lv->dimensions.empty() ? 0 : std::max(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                        callee_lv->unpacked_elements.assign(tot, LogicVal::make_x(callee_lv->elem_width));
                    }
                }

                ExpressionNode* val_expr = nullptr;
                if (bindings[i].is_passed) {
                    if (bindings[i].actual_expr != nullptr) {
                        val_expr = bindings[i].actual_expr;
                    } else {
                        if (p.default_value) {
                            val_expr = p.default_value.get();
                        } else {
                            throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + p.name + "' without default value in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.3");
                        }
                    }
                } else {
                    if (p.default_value) {
                        val_expr = p.default_value.get();
                    } else {
                        throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + p.name + "' without default value in task call '" + tcall->task_name + "' per IEEE 1800-2023 section 13.5.3");
                    }
                }

                if (p.direction == "input" || p.direction == "inout" || p.direction == "ref") {
                    if (val_expr) {
                        LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(p.name) : nullptr;
                        if (lv && lv->is_associative_array) {
                            if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                                AssociativeArrayObject* src_a = nullptr;
                                LocalVar* loc = expr_eval.get_context().lookup_local(aid->name);
                                if (loc && loc != lv && loc->is_associative_array) {
                                    src_a = &loc->assoc_array_data;
                                }
                                if (!src_a && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* ploc = it->local_frame.get_var(aid->name);
                                        if (ploc && ploc->is_associative_array) { src_a = &ploc->assoc_array_data; break; }
                                    }
                                }
                                if (!src_a) src_a = engine.get_assoc_array(aid->name, bp.scope);
                                if (src_a) {
                                    lv->assoc_array_data = *src_a;
                                    lv->assoc_array_data.name = p.name;
                                }
                            }
                        } else if (lv && lv->is_dynamic_array) {
                            if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                                DynamicArrayObject* src_da = nullptr;
                                LocalVar* loc = expr_eval.get_context().lookup_local(aid->name);
                                if (loc && loc != lv && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                                if (!src_da && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* ploc = it->local_frame.get_var(aid->name);
                                        if (ploc && ploc->is_dynamic_array) { src_da = &ploc->dyn_array_data; break; }
                                    }
                                }
                                if (!src_da) src_da = engine.get_dynamic_array(aid->name, bp.scope);
                                if (src_da) {
                                    lv->dyn_array_data = *src_da;
                                    lv->dyn_array_data.name = p.name;
                                }
                            }
                        } else if (lv && lv->is_queue) {
                            if (auto aid = dynamic_cast<IdentifierNode*>(val_expr)) {
                                QueueObject* src_q = nullptr;
                                LocalVar* loc = expr_eval.get_context().lookup_local(aid->name);
                                if (loc && loc != lv && loc->is_queue) src_q = &loc->queue_data;
                                if (!src_q && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* ploc = it->local_frame.get_var(aid->name);
                                        if (ploc && ploc->is_queue) { src_q = &ploc->queue_data; break; }
                                    }
                                }
                                if (!src_q) src_q = engine.get_queue(aid->name, bp.scope);
                                if (src_q) {
                                    lv->queue_data = *src_q;
                                    lv->queue_data.name = p.name;
                                }
                            }
                        } else if (lv && lv->is_unpacked_array) {
                            LogicVal arg_val = eval_expr(val_expr, bp.scope);
                            if (arg_val.is_unpacked) {
                                lv->unpacked_elements = arg_val.unpacked_elements;
                            } else {
                                auto elems = expr_eval.eval_array_expr(val_expr, bp.scope);
                                if (!elems.empty()) lv->unpacked_elements = elems;
                            }
                        } else {
                            LogicVal arg_val = eval_expr(val_expr, bp.scope);
                            expr_eval.get_context().set_local_value(p.name, LogicOps::cast_width(arg_val, w, p.is_signed));
                        }
                    }
                }

                if (p.direction == "output" || p.direction == "inout") {
                    if (bindings[i].actual_expr) {
                        if (auto id = dynamic_cast<IdentifierNode*>(bindings[i].actual_expr)) {
                            output_bindings.push_back({p.name, id->name});
                        }
                    }
                }
            }

            std::string saved_scope = bp.scope;
            if (!target_task->scope.empty()) {
                bp.scope = target_task->scope;
            } else if (engine.task_map.count(tcall->task_name) && engine.timescale_map.count(tcall->task_name)) {
                bp.scope = "$unit";
            }

            for (auto& s : target_task->body) {
                execute_statement(s.get(), bp);
                if (!engine.scheduler.is_active()) break;
            }
            bp.scope = saved_scope;

            // Save output values from task frame
            std::vector<std::pair<std::string, LogicVal>> output_vals;
            for (const auto& binding : output_bindings) {
                LocalVar* lv = expr_eval.get_context().current_frame() ? expr_eval.get_context().current_frame()->get_var(binding.first) : nullptr;
                if (lv) {
                    output_vals.push_back({binding.second, lv->value});
                }
            }

            // Pop task frame
            expr_eval.get_context().pop_frame();

            // Write back output values to caller context
            for (const auto& out : output_vals) {
                bool written = false;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* caller_local = expr_eval.get_context().lookup_local(out.first);
                    if (caller_local) {
                        caller_local->value = LogicOps::cast_width(out.second, caller_local->width, caller_local->is_signed);
                        written = true;
                    }
                }
                if (!written && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(out.first);
                        if (local) {
                            local->value = LogicOps::cast_width(out.second, local->width, local->is_signed);
                            written = true;
                            break;
                        }
                    }
                }
                if (!written) {
                    std::string scoped_target = bp.scope.empty() ? out.first : (bp.scope + "." + out.first);
                    size_t net_id = (size_t)-1;
                    if (engine.net_map.find(scoped_target) != engine.net_map.end()) net_id = engine.net_map.at(scoped_target);
                    else if (engine.net_map.find(out.first) != engine.net_map.end()) net_id = engine.net_map.at(out.first);
                    if (net_id != (size_t)-1) {
                        auto& net = engine.netlist[net_id];
                        net.set(LogicOps::cast_width(out.second, net.width, net.is_signed));
                    }
                }
            }
            return;
        }
        return;
    }

    if (auto rstmt = dynamic_cast<RandomizeStatementNode*>(stmt)) {
        if (rstmt->call) {
            eval_expr(rstmt->call.get(), bp.scope);
        }
        return;
    }

    if (auto delay = dynamic_cast<DelayStatementNode*>(stmt)) {
        return;
    }

    if (auto sfmt = dynamic_cast<SFormatStatementNode*>(stmt)) {
        if (!sfmt->target_expr || !sfmt->format_expr) {
            throw std::runtime_error("[CAS-DTINPCIL] $sformat requires at least 2 arguments per IEEE 1800-2023 section 20.14");
        }
        LogicVal fmt_val = eval_expr(sfmt->format_expr.get(), bp.scope);
        if (!fmt_val.is_string) {
            throw std::runtime_error("[CAS-DTINPCIL] Format argument in $sformat must evaluate to a string type per IEEE 1800-2023 section 20.14");
        }
        std::vector<LogicVal> arg_vals;
        for (const auto& a : sfmt->arg_exprs) {
            arg_vals.push_back(eval_expr(a.get(), bp.scope));
        }
        std::string formatted = ExprEvaluator::format_systemverilog_string(fmt_val.str_val, arg_vals, engine.get_sim_time());
        LogicVal res = LogicVal::make_string(formatted);

        if (auto id = dynamic_cast<IdentifierNode*>(sfmt->target_expr.get())) {
            write_variable(id->name, res, bp);
        } else if (auto ma = dynamic_cast<MemberAccessNode*>(sfmt->target_expr.get())) {
            if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_property(ma->member_name)) {
                expr_eval.get_current_this()->set_property(ma->member_name, res);
            } else {
                write_variable(ma->var_name + "." + ma->member_name, res, bp);
            }
        } else {
            expr_eval.writeback_lvalue(sfmt->target_expr.get(), res, bp.scope);
        }
        return;
    }

    if (auto disp = dynamic_cast<DisplayStatementNode*>(stmt)) {
        if (disp->is_on_off_control) {
            engine.set_monitor_allowed(disp->monitor_enable);
            return;
        }

        if (disp->is_monitor) {
            std::function<void(ExpressionNode*)> check_mon_expr = [&](ExpressionNode* expr) {
                if (!expr) return;
                if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
                    if (engine.is_covergroup_handle(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup handle '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 19 & 21.2.3");
                    }
                    if (engine.is_class_handle(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class handle '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 8.4 & 21.2.3");
                    }
                    if (engine.is_queue(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 7.10.4 & 21.2.3");
                    }
                    if (engine.is_dynamic_array(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 7.5 & 21.2.3");
                    }
                    if (engine.is_assoc_array(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 7.8 & 21.2.3");
                    }
                    if (engine.is_property(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: property '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 16 & 21.2.3");
                    }
                    if (engine.is_sequence(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 16 & 21.2.3");
                    }
                    if (engine.is_assertion(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: assertion '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 16 & 21.2.3");
                    }
                    if (engine.is_chandle(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: chandle '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 35.5.4 & 21.2.3");
                    }
                    if (engine.is_semaphore(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: semaphore handle '" + id->name + "' used in $monitor per IEEE 1800-2023 section 15.3 & 21.2.3");
                    }
                    if (engine.is_mailbox(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: mailbox handle '" + id->name + "' used in $monitor per IEEE 1800-2023 section 15.4 & 21.2.3");
                    }
                    std::string s_id = bp.scope.empty() ? id->name : (bp.scope + "." + id->name);
                    if (engine.is_open_array(id->name, bp.scope) ||
                        engine.memory_map.find(s_id) != engine.memory_map.end() ||
                        engine.memory_map.find(id->name) != engine.memory_map.end()) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: open array handle or unpacked array '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 35.5.6.1 & 21.2.3");
                    }
                    if (engine.is_sva_local_var(id->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence or property local variable '" + id->name + "' used directly in $monitor per IEEE 1800-2023 section 16.10 & 21.2.3");
                    }
                } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
                    if (engine.is_sva_local_var(idx->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence or property local variable '" + idx->name + "[]' used in $monitor per IEEE 1800-2023 section 16.10 & 21.2.3");
                    }
                    if (engine.is_queue(idx->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue index select '" + idx->name + "[]' used in $monitor per IEEE 1800-2023 section 7.10.4 & 21.2.3");
                    }
                    if (engine.is_dynamic_array(idx->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array index select '" + idx->name + "[]' used in $monitor per IEEE 1800-2023 section 7.5 & 21.2.3");
                    }
                    if (engine.is_assoc_array(idx->name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array index select '" + idx->name + "[]' used in $monitor per IEEE 1800-2023 section 7.8 & 21.2.3");
                    }
                    check_mon_expr(idx->msb_expr.get());
                    check_mon_expr(idx->lsb_expr.get());
                } else if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
                    if (engine.is_covergroup_handle(ma->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup item '" + ma->var_name + "." + ma->member_name + "' used in $monitor per IEEE 1800-2023 section 19 & 21.2.3");
                    }
                    if (engine.is_class_handle(ma->var_name, bp.scope) || ma->var_name == "this" || ma->var_name == "super") {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class property '" + ma->var_name + "." + ma->member_name + "' used in $monitor per IEEE 1800-2023 section 8.4 & 21.2.3");
                    }
                } else if (dynamic_cast<SysCastCallNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '$cast' used directly in $monitor per IEEE 1800-2023 section 8.16 & 21.2.3");
                } else if (dynamic_cast<NullNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'null' literal used directly in $monitor per IEEE 1800-2023 section 8.4 & 21.2.3");
                } else if (dynamic_cast<ClassNewNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class constructor 'new()' used in $monitor per IEEE 1800-2023 section 8.7 & 21.2.3");
                } else if (dynamic_cast<ThisNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'this' used directly in $monitor per IEEE 1800-2023 section 8.11 & 21.2.3");
                } else if (dynamic_cast<RandomizeCallNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'randomize()' used directly in $monitor per IEEE 1800-2023 section 18 & 21.2.3");
                } else if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: static class method '" + smc->class_type_name + "::" + smc->method_name + "()' used directly in $monitor per IEEE 1800-2023 section 8.25 & 21.2.3");
                } else if (auto mc = dynamic_cast<MethodCallNode*>(expr)) {
                    if (engine.is_covergroup_handle(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 19 & 21.2.3");
                    }
                    if (engine.is_class_handle(mc->var_name, bp.scope) || mc->var_name == "this") {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 8.5 & 21.2.3");
                    }
                    if (engine.is_queue(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 7.10.4 & 21.2.3");
                    }
                    if (engine.is_dynamic_array(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 7.5 & 21.2.3");
                    }
                    if (engine.is_assoc_array(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 7.8 & 21.2.3");
                    }
                    if (engine.is_semaphore(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: semaphore method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 15.3 & 21.2.3");
                    }
                    if (engine.is_mailbox(mc->var_name, bp.scope)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: mailbox method '" + mc->var_name + "." + mc->method_name + "()' used in $monitor per IEEE 1800-2023 section 15.4 & 21.2.3");
                    }
                    for (auto& a : mc->args) check_mon_expr(a.get());
                } else if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
                    if (bin->op == "==" || bin->op == "!=") {
                        auto is_null = [](ExpressionNode* e) {
                            return dynamic_cast<NullNode*>(e) != nullptr;
                        };
                        auto is_chandle_expr = [&](ExpressionNode* e) {
                            if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                                return engine.is_chandle(id->name, bp.scope) ||
                                       engine.is_semaphore(id->name, bp.scope) ||
                                       engine.is_mailbox(id->name, bp.scope);
                            }
                            return false;
                        };
                        if ((is_chandle_expr(bin->lhs.get()) && is_null(bin->rhs.get())) ||
                            (is_null(bin->lhs.get()) && is_chandle_expr(bin->rhs.get()))) {
                            return;
                        }
                    }
                    check_mon_expr(bin->lhs.get());
                    check_mon_expr(bin->rhs.get());
                } else if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
                    check_mon_expr(un->operand.get());
                } else if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
                    check_mon_expr(ter->condition.get());
                    check_mon_expr(ter->true_expr.get());
                    check_mon_expr(ter->false_expr.get());
                } else if (auto sf = dynamic_cast<SysSampledFuncNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sampled value function '" + sf->func_name + "' used directly in $monitor per IEEE 1800-2023 section 16.9.3 & 21.2.3");
                } else if (dynamic_cast<SequenceRepetitionNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] SVA sequence repetition operator used directly in $monitor per IEEE 1800-2023 section 16.9.2 & 21.2.3");
                } else if (dynamic_cast<SequenceConcatNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] SVA sequence concatenation used directly in $monitor per IEEE 1800-2023 section 16.9.2 & 21.2.3");
                } else if (dynamic_cast<SequenceMatchItemNode*>(expr)) {
                    throw std::runtime_error("[CAS-DTINPCIL] SVA sequence match item used directly in $monitor per IEEE 1800-2023 section 16.10, 16.11 & 21.2.3");
                } else if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
                    if (engine.dpi_import_map.find(fc->func_name) != engine.dpi_import_map.end()) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C foreign function '" + fc->func_name + "' used directly in $monitor per IEEE 1800-2023 section 35 & 21.2.3");
                    }
                    if (engine.dpi_export_map.find(fc->func_name) != engine.dpi_export_map.end() ||
                        engine.dpi_export_map.find(bp.scope + "." + fc->func_name) != engine.dpi_export_map.end()) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C exported function '" + fc->func_name + "' used directly in $monitor per IEEE 1800-2023 section 35 & 21.2.3");
                    }
                    for (auto& a : fc->args) check_mon_expr(a.get());
                }
            };
            for (const auto& arg : disp->arg_exprs) {
                check_mon_expr(arg.get());
            }
            engine.monitor_session.active = true;
            engine.monitor_session.scope = bp.scope;
            engine.monitor_session.format_string = disp->format_string;
            engine.monitor_session.default_radix = disp->default_radix;
            engine.monitor_session.args.clear();
            engine.monitor_session.arg_exprs.clear();
            for (auto& arg : disp->arg_exprs) {
                if (auto id = dynamic_cast<IdentifierNode*>(arg.get())) {
                    engine.monitor_session.args.push_back(id->name);
                }
                engine.monitor_session.arg_exprs.push_back(arg ? arg->clone() : nullptr);
            }
            engine.monitor_session.has_leading_time = disp->has_leading_time;
            engine.monitor_session.src_file = disp->src_file;
            engine.monitor_session.src_line = disp->src_line;
            engine.monitor_session.prev_values.clear();
        } else {
            if (!engine.is_display_allowed()) return;

            engine.record_display_location(disp->is_write ? "$write" : "$display", disp->src_file, disp->src_line);
            if (engine.is_studio_mode() && !disp->is_write) {
                if (!disp->src_file.empty() && disp->src_line > 0) {
                    std::cout << "[CAS $display " << disp->src_file << ":" << disp->src_line << "] ";
                } else {
                    std::cout << "[CAS $display] ";
                }
            }

            std::string effective_fmt = disp->format_string;
            size_t start_arg_idx = 0;
            if (effective_fmt.empty() && !disp->arg_exprs.empty()) {
                LogicVal first_val = eval_expr(disp->arg_exprs[0].get(), bp.scope);
                if (first_val.is_string && first_val.str_val.find('%') != std::string::npos) {
                    effective_fmt = first_val.str_val;
                    start_arg_idx = 1;
                }
            }

            if (effective_fmt.empty()) {
                for (size_t i = 0; i < disp->arg_exprs.size(); ++i) {
                    LogicVal val = eval_expr(disp->arg_exprs[i].get(), bp.scope);
                    if (val.is_string) {
                        std::cout << val.str_val;
                    } else if (val.is_real) {
                        if (disp->default_radix == 'd') std::cout << (int64_t)std::llround(val.real_val);
                        else std::cout << val.real_val;
                    } else if (val.is_unknown() && disp->default_radix == 'd') {
                        if (val.width <= 64 && val.aval == 0 && val.bval != 0) std::cout << "z";
                        else std::cout << "x";
                    } else if (disp->default_radix == 'b') {
                        std::cout << val.to_bin_string();
                    } else if (disp->default_radix == 'o') {
                        std::cout << val.to_oct_string();
                    } else if (disp->default_radix == 'h' || disp->default_radix == 'x') {
                        std::cout << val.to_hex_string(true);
                    } else { // 'd'
                        print_default_dec(val);
                    }
                }
                if (disp->is_write) {
                    std::cout << std::flush;
                } else {
                    std::cout << "\n";
                }
                return;
            }

            if (disp->has_leading_time) {
                std::cout << engine.get_sim_time() << " ";
            }
            size_t arg_idx = start_arg_idx;
            size_t fmt_len = effective_fmt.size();
            for (size_t i = 0; i < fmt_len; ++i) {
                if (effective_fmt[i] == '%' && i + 1 < fmt_len) {
                    ++i;
                    if (effective_fmt[i] == '%') {
                        std::cout << '%';
                        continue;
                    }
                    bool pad_zero = false;
                    int width = 0;
                    if (effective_fmt[i] == '0') {
                        pad_zero = true;
                        ++i;
                    }
                    while (i < fmt_len && std::isdigit((unsigned char)effective_fmt[i])) {
                        width = width * 10 + (effective_fmt[i] - '0');
                        ++i;
                    }
                    int precision = -1;
                    if (i < fmt_len && effective_fmt[i] == '.') {
                        ++i;
                        precision = 0;
                        while (i < fmt_len && std::isdigit((unsigned char)effective_fmt[i])) {
                            precision = precision * 10 + (effective_fmt[i] - '0');
                            ++i;
                        }
                    }
                    char spec = (i < fmt_len) ? effective_fmt[i] : ' ';
                    if (spec == 'm') {
                        std::cout << bp.scope;
                        continue;
                    }

                    if (arg_idx < disp->arg_exprs.size()) {
                        LogicVal val = eval_expr(disp->arg_exprs[arg_idx++].get(), bp.scope);
                        if (spec == 'c') {
                            char ch = static_cast<char>(val.aval & 0xFF);
                            std::cout << ch;
                        } else if (spec == 's') {
                            std::cout << val.to_ascii_string();
                        } else if (val.is_unknown() && (spec == 'd' || spec == 't')) {
                            std::cout << "x";
                        } else if (spec == 'd' || spec == 't') {
                            if (val.is_real) {
                                std::cout << (int64_t)std::llround(val.real_val);
                            } else if (val.is_signed) {
                                std::cout << val.to_signed();
                            } else {
                                if (val.width <= 64) std::cout << val.aval;
                                else std::cout << val.to_dec_string();
                            }
                        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                            std::cout << format_real_with_spec(val.to_real(), pad_zero, width, precision, spec);
                        } else if (spec == 'b') {
                            std::cout << val.to_bin_string();
                        } else if (spec == 'o') {
                            std::cout << val.to_oct_string();
                        } else if (spec == 'h' || spec == 'x' || spec == 'H' || spec == 'X') {
                            std::string hx = val.to_hex_string(true);
                            if (spec == 'H' || spec == 'X') {
                                for (char& c : hx) c = (char)std::toupper((unsigned char)c);
                            }
                            if (pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = "0" + hx;
                            } else if (!pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = " " + hx;
                            } else if (!pad_zero && width == 0) {
                                size_t hex_digits = (val.width + 3) / 4;
                                while (hx.size() < hex_digits) hx = "0" + hx;
                            }
                            std::cout << hx;
                        } else {
                            if (val.width <= 64) std::cout << val.aval;
                            else std::cout << val.to_dec_string();
                        }
                    }
                } else {
                    std::cout << effective_fmt[i];
                }
            }
            while (arg_idx < disp->arg_exprs.size()) {
                LogicVal val = eval_expr(disp->arg_exprs[arg_idx++].get(), bp.scope);
                if (val.is_string) {
                    std::cout << val.str_val;
                } else if (val.is_real) {
                    if (disp->default_radix == 'd') std::cout << (int64_t)std::llround(val.real_val);
                    else std::cout << val.real_val;
                } else if (val.is_unknown() && disp->default_radix == 'd') {
                    if (val.width <= 64 && val.aval == 0 && val.bval != 0) std::cout << "z";
                    else std::cout << "x";
                } else if (disp->default_radix == 'b') {
                    std::cout << val.to_bin_string();
                } else if (disp->default_radix == 'o') {
                    std::cout << val.to_oct_string();
                } else if (disp->default_radix == 'h' || disp->default_radix == 'x') {
                    std::cout << val.to_hex_string(true);
                } else {
                    print_default_dec(val);
                }
            }
            if (disp->is_write) {
                std::cout << std::flush;
            } else {
                std::cout << "\n";
            }
        }
        return;
    }

    if (auto sev = dynamic_cast<SeverityTaskStatementNode*>(stmt)) {
        std::string prefix = "";
        switch (sev->level) {
            case SeverityLevel::INFO: prefix = "Info"; break;
            case SeverityLevel::WARNING: prefix = "Warning"; break;
            case SeverityLevel::ERROR: prefix = "Error"; break;
            case SeverityLevel::FATAL: prefix = "Fatal"; break;
        }

        std::string fname = sev->src_file;
        size_t last_slash = fname.find_last_of("/\\");
        if (last_slash != std::string::npos) fname = fname.substr(last_slash + 1);

        std::string scope_str = bp.scope.empty() ? "$root" : bp.scope;
        std::string prec_unit = Lexer::get_time_precision_unit();
        if (prec_unit.empty()) prec_unit = "ps";

        // Emit location header matching Synopsys VCS line-for-line:
        // Prefix: "<filename>", <line>: <scope_path>: at time <time> <unit>
        std::cout << prefix << ": \"" << fname << "\", " << sev->src_line
                  << ": " << scope_str << ": at time "
                  << engine.get_sim_time() << " " << prec_unit << "\n";

        // Format and emit message line
        if (!sev->format_string.empty()) {
            size_t arg_idx = 0;
            size_t fmt_len = sev->format_string.size();
            for (size_t i = 0; i < fmt_len; ++i) {
                if (sev->format_string[i] == '%' && i + 1 < fmt_len) {
                    ++i;
                    if (sev->format_string[i] == '%') {
                        std::cout << '%';
                        continue;
                    }
                    bool pad_zero = false;
                    int width = 0;
                    if (sev->format_string[i] == '0') {
                        pad_zero = true;
                        ++i;
                    }
                    while (i < fmt_len && std::isdigit((unsigned char)sev->format_string[i])) {
                        width = width * 10 + (sev->format_string[i] - '0');
                        ++i;
                    }
                    int precision = -1;
                    if (i < fmt_len && sev->format_string[i] == '.') {
                        ++i;
                        precision = 0;
                        while (i < fmt_len && std::isdigit((unsigned char)sev->format_string[i])) {
                            precision = precision * 10 + (sev->format_string[i] - '0');
                            ++i;
                        }
                    }
                    char spec = (i < fmt_len) ? sev->format_string[i] : ' ';

                    if (arg_idx < sev->arg_exprs.size()) {
                        LogicVal val = eval_expr(sev->arg_exprs[arg_idx++].get(), bp.scope);
                        if (spec == 's') {
                            std::cout << val.to_ascii_string();
                        } else if (val.is_unknown() && (spec == 'd' || spec == 't')) {
                            std::cout << "x";
                        } else if (spec == 'd' || spec == 't') {
                            if (val.is_real) {
                                std::cout << (int64_t)std::llround(val.real_val);
                            } else if (val.is_signed) {
                                std::cout << val.to_signed();
                            } else {
                                if (val.width <= 64) std::cout << val.aval;
                                else std::cout << val.to_dec_string();
                            }
                        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                            std::cout << format_real_with_spec(val.to_real(), pad_zero, width, precision, spec);
                        } else if (spec == 'b') {
                            std::cout << val.to_bin_string();
                        } else if (spec == 'o') {
                            std::cout << val.to_oct_string();
                        } else if (spec == 'h' || spec == 'x' || spec == 'H' || spec == 'X') {
                            std::string hx = val.to_hex_string(true);
                            if (spec == 'H' || spec == 'X') {
                                for (char& c : hx) c = (char)std::toupper((unsigned char)c);
                            }
                            if (pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = "0" + hx;
                            } else if (!pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = " " + hx;
                            } else if (!pad_zero && width == 0) {
                                size_t hex_digits = (val.width + 3) / 4;
                                while (hx.size() < hex_digits) hx = "0" + hx;
                            }
                            std::cout << hx;
                        } else {
                            if (val.width <= 64) std::cout << val.aval;
                            else std::cout << val.to_dec_string();
                        }
                    }
                } else {
                    std::cout << sev->format_string[i];
                }
            }
            while (arg_idx < sev->arg_exprs.size()) {
                std::cout << " ";
                LogicVal val = eval_expr(sev->arg_exprs[arg_idx++].get(), bp.scope);
                if (val.is_string) std::cout << val.str_val;
                else if (val.is_real) std::cout << val.real_val;
                else if (val.is_unknown()) std::cout << "x";
                else if (val.is_signed) std::cout << val.to_signed();
                else if (val.width <= 64) std::cout << val.aval;
                else std::cout << val.to_dec_string();
            }
            std::cout << "\n";
        } else if (!sev->arg_exprs.empty()) {
            for (size_t a_i = 0; a_i < sev->arg_exprs.size(); ++a_i) {
                if (a_i > 0) std::cout << " ";
                LogicVal val = eval_expr(sev->arg_exprs[a_i].get(), bp.scope);
                if (val.is_string) std::cout << val.str_val;
                else if (val.is_real) std::cout << val.real_val;
                else if (val.is_unknown()) std::cout << "x";
                else if (val.is_signed) std::cout << val.to_signed();
                else if (val.width <= 64) std::cout << val.aval;
                else std::cout << val.to_dec_string();
            }
            std::cout << "\n";
        }

        if (sev->level == SeverityLevel::FATAL) {
            int64_t f_num = 1;
            if (sev->finish_number) {
                LogicVal fn_val = eval_expr(sev->finish_number.get(), bp.scope);
                f_num = fn_val.to_signed();
            }
            if (f_num < 0 || f_num > 2) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: $fatal finish number must be 0, 1, or 2 (got " + std::to_string(f_num) + ") per IEEE 1800-2023 section 20.10");
            }
            if (f_num == 1 || f_num == 2) {
                if (engine.is_finish_msg_allowed()) {
                    std::cout << "[CAS $fatal " << fname << ":" << sev->src_line << "] Simulation Terminated at time " << engine.get_sim_time() << ".\n";
                }
            }
            engine.set_fatal_error(1);
            engine.scheduler.terminate();
            bp.completed = true;
            return;
        }
        return;
    }

    if (auto fin = dynamic_cast<FinishStatementNode*>(stmt)) {
        AsyncTraceBuffer::instance().flush();
        for (auto& pair : engine.open_files) {
            if (pair.second.stream) pair.second.stream->flush();
            if (pair.second.fp) std::fflush(pair.second.fp);
        }
        if (engine.is_finish_msg_allowed()) {
            engine.record_display_location("$finish", fin->src_file, fin->src_line);
            if (!fin->src_file.empty() && fin->src_line > 0) {
                std::cout << "[CAS $finish " << fin->src_file << ":" << fin->src_line << "] Simulation Terminated at time " << engine.get_sim_time() << ".\n";
            } else {
                std::cout << "[CAS $finish] Simulation Terminated at time " << engine.get_sim_time() << ".\n";
            }
        }
        engine.scheduler.terminate();
        bp.completed = true;
        return;
    }

    if (auto ex = dynamic_cast<ExitStatementNode*>(stmt)) {
        bp.completed = true;
        return;
    }

    // IEEE 1800-2023 §10.6.1: Non-blocking Assignment (with optional intra-assignment delay)
    if (auto nassign = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        if (nassign->stream_lhs) {
            execute_streaming_assign(nassign->stream_lhs.get(), nassign->rhs.get(), bp, true);
            return;
        }

        if (nassign->lhs_targets.size() > 1) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            int shift = 0;
            for (int i = (int)nassign->lhs_targets.size() - 1; i >= 0; --i) {
                std::string target_name = nassign->lhs_targets[i];
                ExpressionNode* target_expr = (i < (int)nassign->lhs_target_exprs.size()) ? nassign->lhs_target_exprs[i].get() : nullptr;
                uint32_t slice_offset = 0;
                uint32_t slice_width = 0;
                bool is_sliced = false;

                if (auto inode = dynamic_cast<IndexSelectNode*>(target_expr)) {
                    target_name = inode->name;
                    if (inode->is_part_select) {
                        uint64_t msb = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t lsb = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)std::min(msb, lsb);
                        slice_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        is_sliced = true;
                    } else if (inode->is_plus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)base;
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->is_minus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)(base >= w ? (base - w + 1) : 0);
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->msb_expr) {
                        uint64_t b_idx = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)b_idx;
                        slice_width = 1;
                        is_sliced = true;
                    }
                }

                LocalVar* local = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    local = expr_eval.get_context().lookup_local(target_name);
                }
                if (!local && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        local = it->local_frame.get_var(target_name);
                        if (local) break;
                    }
                }
                if (local) {
                    uint32_t width = is_sliced ? slice_width : local->width;
                    LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                    if (is_sliced) {
                        local->value.deposit_slice(slice_offset, slice_width, piece);
                    } else {
                        local->value = piece;
                    }
                    if (local->type_name == "bit" || local->type_name == "int" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint") {
                        local->value.bval = 0;
                        if (!local->value.wide_bval.empty()) {
                            std::fill(local->value.wide_bval.begin(), local->value.wide_bval.end(), 0ULL);
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                    shift += width;
                } else {
                    size_t net_id = (size_t)-1;
                    for (const auto& kv : bp.active_explicit_imports) {
                        if (kv.first == target_name) {
                            std::string qname = kv.second.first + "::" + kv.second.second;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.active_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        net_id = engine.get_net_id(bp.scope, target_name);
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& kv : bp.module_explicit_imports) {
                            if (kv.first == target_name) {
                                std::string qname = kv.second.first + "::" + kv.second.second;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    break;
                                }
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.module_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id != (size_t)-1) {
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        uint32_t width = is_sliced ? slice_width : engine.netlist[target_id].width;
                        if (!engine.netlist[target_id].has_procedural_assign) {
                            LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                            LogicVal casted = (engine.netlist[target_id].type_name == "string" || piece.is_string ||
                                               engine.netlist[target_id].type_name == "real" || engine.netlist[target_id].type_name == "shortreal")
                                ? piece
                                : LogicOps::cast_width(piece, width, engine.netlist[target_id].is_signed && piece.is_signed);
                            if (nassign->has_intra_event) {
                                size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);
                                if (trig_net_id != (size_t)-1) {
                                    engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, target_id, casted);
                                }
                            } else if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba(wake_time, target_id, casted, slice_offset, slice_width, is_sliced);
                            } else {
                                engine.scheduler.queue_nba(target_id, casted, slice_offset, slice_width, is_sliced);
                            }
                        }
                        shift += width;
                    } else {
                        shift += is_sliced ? slice_width : 32;
                    }
                }
            }
            return;
        }

        // FAST PATH: bound non-blocking assignment without bit-select, intra-event, or delay
        if (nassign->is_bound && nassign->cached_net_id != UINT32_MAX && !nassign->bit_idx && !nassign->has_intra_event && nassign->intra_delay == 0) {
            bool is_shadowed = false;
            if (!bp.active_wildcard_imports.empty() || !bp.active_explicit_imports.empty()) {
                is_shadowed = true;
            } else if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().lookup_local(nassign->target)) {
                is_shadowed = true;
            } else if (!bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (it->local_frame.get_var(nassign->target)) { is_shadowed = true; break; }
                }
            } else if (dynamic_cast<TaggedUnionExprNode*>(nassign->rhs.get())) {
                is_shadowed = true;
            }
            if (!is_shadowed) {
                uint32_t net_id = nassign->cached_net_id;
                if (!engine.netlist[net_id].has_procedural_assign) {
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    LogicVal casted = (engine.netlist[net_id].type_name == "string" || rhs_val.is_string ||
                                       engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                        ? rhs_val
                        : LogicOps::cast_width(rhs_val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed && rhs_val.is_signed);
                    engine.scheduler.queue_nba(net_id, casted);
                }
                return;
            }
        }

        std::string target_name = nassign->target;
        std::string base_var = target_name;
        std::string member_name = "";
        auto dot_pos = target_name.rfind('.');
        if (dot_pos != std::string::npos) {
            base_var = target_name.substr(0, dot_pos);
            member_name = target_name.substr(dot_pos + 1);
        }

        if (!member_name.empty()) {
            VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base_var, bp.scope, expr_eval.get_current_this(), &bp);
            if (vif.is_valid_vif) {
                size_t target_net_id = engine.resolve_vif_net_id(vif, member_name);
                if (target_net_id != (size_t)-1) {
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                    engine.scheduler.queue_nba(target_net_id, casted);
                    return;
                }
            }

            size_t cb_id = engine.get_clocking_block_id(base_var, bp.scope);
            if (cb_id != (size_t)-1) {
                auto& cb = engine.clocking_blocks[cb_id];
                auto sig_it = cb.signals.find(member_name);
                if (sig_it != cb.signals.end()) {
                    if (sig_it->second.direction == "input") {
                        throw std::runtime_error("[CAS-DTINPCIL] Attempted to drive input clocking block signal '" + member_name + "' per IEEE 1800-2023 section 14.16");
                    }
                    size_t target_net_id = sig_it->second.net_id;
                    if (target_net_id != (size_t)-1) {
                        LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                        LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                        uint64_t skew_ticks = sig_it->second.skew_ticks;
                        if (cb.fired_in_time_slot) {
                            if (skew_ticks == 0) {
                                engine.scheduler.queue_nba(target_net_id, casted);
                            } else {
                                uint64_t wake_time = engine.scheduler.get_sim_time() + skew_ticks;
                                engine.scheduler.queue_delayed_nba(wake_time, target_net_id, casted);
                            }
                        } else {
                            cb.pending_drives.push_back({target_net_id, casted, skew_ticks});
                        }
                        return;
                    }
                }
            }
        }

        LocalVar* local = nullptr;
        if (expr_eval.get_context().has_active_frame()) {
            local = expr_eval.get_context().lookup_local(base_var);
        }
        if (!local && !bp.call_stack.empty()) {
            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                local = it->local_frame.get_var(base_var);
                if (local) break;
            }
        }
        if (local) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (rhs_val.is_tagged_union) {
                rhs_val = pack_tagged_union_if_needed(rhs_val, local->type_name, base_var, local->width, bp.scope);
            }
            if (local->is_dynamic_array) {
                std::vector<LogicVal> elems;
                if (rhs_val.is_unpacked) {
                    elems = rhs_val.unpacked_elements;
                } else {
                    elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                }
                uint32_t ew = local->dyn_array_data.elem_width;
                bool is_s = local->dyn_array_data.is_signed;
                for (auto& el : elems) el = LogicOps::cast_width(el, ew, is_s);
                local->dyn_array_data.elements = std::move(elems);
                return;
            }
            if (local->is_unpacked_array) {
                if (nassign->bit_idx) {
                    LogicVal idx_val = eval_expr(nassign->bit_idx.get(), bp.scope);
                    if (!idx_val.is_unknown()) {
                        int64_t idx = (int64_t)idx_val.aval;
                        int64_t rel_idx = idx - local->arr_start_idx;
                        if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                            if (nassign->bit_idx2) {
                                LogicVal msb_val = eval_expr(nassign->bit_idx2.get(), bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    if (nassign->bit_lsb2) {
                                        LogicVal lsb_val = eval_expr(nassign->bit_lsb2.get(), bp.scope);
                                        if (nassign->is_plus_colon2) {
                                            lsb = msb_val.aval;
                                            slice_w = lsb_val.aval;
                                            msb = lsb + slice_w - 1;
                                        } else if (nassign->is_minus_colon2) {
                                            slice_w = lsb_val.aval;
                                            msb = msb_val.aval;
                                            lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                        } else {
                                            msb = msb_val.aval;
                                            lsb = lsb_val.aval;
                                            if (msb < lsb) std::swap(msb, lsb);
                                            slice_w = msb - lsb + 1;
                                        }
                                    } else {
                                        lsb = msb_val.aval;
                                        slice_w = 1;
                                        msb = lsb;
                                    }
                                    local->unpacked_elements[rel_idx].deposit_slice(lsb, slice_w, rhs_val);
                                }
                            } else {
                                local->unpacked_elements[rel_idx] = LogicOps::cast_width(rhs_val, local->elem_width, local->is_signed);
                            }
                            std::string elem_vname = base_var + "[" + std::to_string(idx) + "]";
                            if (expr_eval.get_context().has_active_frame()) {
                                LocalVar* elem_lv = expr_eval.get_context().lookup_local(elem_vname);
                                if (elem_lv) elem_lv->value = rhs_val;
                            }
                            if (!bp.call_stack.empty()) {
                                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                    LocalVar* elem_lv = it->local_frame.get_var(elem_vname);
                                    if (elem_lv) { elem_lv->value = rhs_val; break; }
                                }
                            }
                        }
                    }
                    return;
                }
                if (auto ucat = dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get())) {
                    bool has_def = false;
                    LogicVal def_v;
                    for (const auto& el : ucat->elements) {
                        if (auto pm = dynamic_cast<PatternMemberNode*>(el.get())) {
                            if (pm->member_name == "default") {
                                has_def = true;
                                def_v = eval_expr(pm->value.get(), bp.scope);
                                break;
                            }
                        }
                    }
                    if (has_def) {
                        for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                            local->unpacked_elements[i] = LogicOps::cast_width(def_v, local->elem_width, local->is_signed);
                        }
                        local->value = rhs_val;
                        return;
                    }
                }
                std::vector<LogicVal> elems;
                if (rhs_val.is_unpacked) {
                    elems = rhs_val.unpacked_elements;
                } else {
                    elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                }
                if (elems.size() != local->unpacked_elements.size()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                        std::to_string(elems.size()) + ") does not match target array size (" +
                        std::to_string(local->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                }
                for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                    local->unpacked_elements[i] = LogicOps::cast_width(elems[i], local->elem_width, local->is_signed);
                }
                local->value = rhs_val;
                return;
            }
            if (!member_name.empty()) {
                const PackedStructType* st = expr_eval.find_struct_type_by_member(local->type_name, member_name, local->width, bp.scope);
                if (st) {
                    const StructMember* sm = st->get_member(member_name);
                    if (sm) {
                        LogicVal ext_val = extend_unsized_literal_if_needed(nassign->rhs.get(), rhs_val, sm->width);
                        local->value.deposit_slice(sm->offset, sm->width, ext_val);
                        return;
                    }
                }
                return;
            }
            if (local->is_class_handle && rhs_val.aval != 0) {
                auto rhs_obj = engine.get_class_object(rhs_val.aval);
                if (rhs_obj && !rhs_obj->is_instance_of(local->class_type_name)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + local->class_type_name + "' per IEEE 1800-2023 section 8.26");
                }
            }
            if (local->type_name == "string" || local->type_name == "string_t" || rhs_val.is_string) {
                if (local->value != rhs_val) {
                    local->value = rhs_val;
                    local->change_counter++;
                }
            } else if (local->type_name == "real" || local->type_name == "shortreal" || local->type_name == "real_t" || local->type_name == "shortreal_t" || rhs_val.is_real) {
                LogicVal rv = LogicVal::make_real(rhs_val.to_real());
                if (local->value != rv) {
                    local->value = rv;
                    local->change_counter++;
                }
            } else {
                LogicVal cv = LogicOps::cast_width(rhs_val, local->width, local->is_signed);
                if ((local->is_2state || local->type_name == "bit" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint" || local->type_name == "int") && !rhs_val.is_queue_empty_pop) {
                    cv.coerce_to_2state();
                }
                if (local->value != cv) {
                    local->value = cv;
                    local->change_counter++;
                }
            }
            return;
        }

        DynamicArrayObject* da_nba = engine.get_dynamic_array(target_name, bp.scope);
        if (da_nba) {
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            std::vector<LogicVal> elems;
            if (rhs_val.is_unpacked) {
                elems = rhs_val.unpacked_elements;
            } else {
                elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
            }
            uint32_t ew = da_nba->elem_width;
            bool is_s = da_nba->is_signed;
            for (auto& el : elems) el = LogicOps::cast_width(el, ew, is_s);
            da_nba->elements = std::move(elems);
            return;
        }

        std::string scoped_mem_nba = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
        if (engine.memory_map.find(scoped_mem_nba) == engine.memory_map.end() &&
            engine.net_map.find(scoped_mem_nba) == engine.net_map.end()) {
            std::string cur_s = bp.scope;
            while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + target_name) == engine.memory_map.end()) {
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
            if (!cur_s.empty()) scoped_mem_nba = cur_s + "." + target_name;
            else if (engine.memory_map.find(target_name) != engine.memory_map.end()) {
                scoped_mem_nba = target_name;
            }
        }
        if (engine.memory_map.find(scoped_mem_nba) != engine.memory_map.end()) {
            auto& mem = engine.memory_map.at(scoped_mem_nba);
            std::vector<ExpressionNode*> mem_indices;
            if (nassign->bit_idx) mem_indices.push_back(nassign->bit_idx.get());
            if (nassign->bit_idx2) mem_indices.push_back(nassign->bit_idx2.get());
            for (const auto& ei : nassign->extra_indices) if (ei) mem_indices.push_back(ei.get());

            size_t U = (mem.unpacked_dims_count > 0) ? mem.unpacked_dims_count : 1;
            size_t num_u = std::min(U, mem_indices.size());
            uint32_t linear_addr = 0;
            bool addr_unknown = false;
            std::vector<uint32_t> u_strides(U, 1);
            if (U <= 1) {
                if (!mem_indices.empty()) {
                    LogicVal iv = eval_expr(mem_indices[0], bp.scope);
                    if (iv.is_unknown()) addr_unknown = true;
                    else linear_addr = (uint32_t)mem.to_word_offset((int64_t)iv.aval);
                }
            } else {
                for (int k = (int)U - 2; k >= 0; --k) {
                    u_strides[k] = u_strides[k + 1] * (uint32_t)mem.dimensions[k + 1].size();
                }
                for (size_t d = 0; d < num_u; ++d) {
                    LogicVal iv = eval_expr(mem_indices[d], bp.scope);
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

            if (!mem_indices.empty()) {
                if (!addr_unknown) {
                    int64_t addr = (int64_t)linear_addr;
                    LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
                    if (mem_indices.size() > U) {
                        ExpressionNode* bit_sel_expr = mem_indices[U];
                        LogicVal msb_val = eval_expr(bit_sel_expr, bp.scope);
                        if (!msb_val.is_unknown()) {
                            uint32_t msb = 0, lsb = 0, slice_w = 0;
                            ExpressionNode* lsb_node = (U == 1) ? nassign->bit_lsb2.get() : nullptr;
                            bool plus_c = (U == 1) ? nassign->is_plus_colon2 : false;
                            bool minus_c = (U == 1) ? nassign->is_minus_colon2 : false;
                            if (lsb_node) {
                                LogicVal lsb_val = eval_expr(lsb_node, bp.scope);
                                if (plus_c) {
                                    lsb = msb_val.aval;
                                    slice_w = lsb_val.aval;
                                    msb = lsb + slice_w - 1;
                                } else if (minus_c) {
                                    slice_w = lsb_val.aval;
                                    msb = msb_val.aval;
                                    lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                } else {
                                    msb = msb_val.aval;
                                    lsb = lsb_val.aval;
                                    if (msb < lsb) std::swap(msb, lsb);
                                    slice_w = msb - lsb + 1;
                                }
                            } else {
                                lsb = msb_val.aval;
                                slice_w = 1;
                                msb = lsb;
                            }
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, addr, rhs_val, lsb, slice_w, true);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, addr, rhs_val, lsb, slice_w, true);
                            }
                        }
                    } else if (nassign->bit_lsb && U <= 1) {
                        std::vector<int64_t> lhs_indices;
                        if (nassign->is_plus_colon) {
                            int64_t base = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t width = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : 1;
                            for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base + i);
                        } else if (nassign->is_minus_colon) {
                            int64_t base = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t width = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : 1;
                            for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base - i);
                        } else {
                            int64_t msb = (int64_t)eval_expr(nassign->bit_idx.get(), bp.scope).aval;
                            int64_t lsb = nassign->bit_lsb ? (int64_t)eval_expr(nassign->bit_lsb.get(), bp.scope).aval : msb;
                            if (msb >= lsb) {
                                for (int64_t i = msb; i >= lsb; --i) lhs_indices.push_back(i);
                            } else {
                                for (int64_t i = msb; i <= lsb; ++i) lhs_indices.push_back(i);
                            }
                        }
                        std::vector<LogicVal> src_elems;
                        if (rhs_val.is_unpacked) {
                            src_elems = rhs_val.unpacked_elements;
                        } else {
                            src_elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                        }
                        for (size_t k = 0; k < lhs_indices.size() && k < src_elems.size(); ++k) {
                            int64_t lhs_idx = lhs_indices[k];
                            int64_t target_addr = (int64_t)mem.to_word_offset(lhs_idx);
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, target_addr, src_elems[k]);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, target_addr, src_elems[k]);
                            }
                        }
                    } else if (num_u < U && mem_indices.size() == num_u) {
                        std::vector<LogicVal> src_elems;
                        if (rhs_val.is_unpacked) {
                            src_elems = rhs_val.unpacked_elements;
                        } else {
                            src_elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
                        }
                        uint32_t subarray_len = (num_u > 0) ? u_strides[num_u - 1] : (uint32_t)mem.words.size();
                        for (size_t k = 0; k < subarray_len && k < src_elems.size(); ++k) {
                            int64_t target_addr = (int64_t)(linear_addr + k);
                            if (nassign->intra_delay > 0) {
                                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                                engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, target_addr, src_elems[k]);
                            } else {
                                engine.scheduler.queue_nba_mem(scoped_mem_nba, target_addr, src_elems[k]);
                            }
                        }
                    } else {
                        if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba_mem(wake_time, scoped_mem_nba, addr, rhs_val);
                        } else {
                            engine.scheduler.queue_nba_mem(scoped_mem_nba, addr, rhs_val);
                        }
                    }
                }
                return;
            }
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get())) {
                bool has_def = false;
                LogicVal def_v;
                for (const auto& el : ucat->elements) {
                    if (auto pm = dynamic_cast<PatternMemberNode*>(el.get())) {
                        if (pm->member_name == "default") {
                            has_def = true;
                            def_v = eval_expr(pm->value.get(), bp.scope);
                            break;
                        }
                    }
                }
                if (has_def) {
                    LogicVal w = LogicOps::cast_width(def_v, mem.word_width, false);
                    for (size_t i = 0; i < mem.depth; ++i) {
                        if (nassign->intra_delay > 0) {
                            engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, i, w);
                        } else {
                            engine.scheduler.queue_nba_mem(scoped_mem_nba, i, w);
                        }
                    }
                    return;
                }
            }
            std::vector<LogicVal> elems;
            if (rhs_val.is_unpacked) {
                elems = rhs_val.unpacked_elements;
            } else {
                elems = expr_eval.eval_array_expr(nassign->rhs.get(), bp.scope);
            }
            if (elems.empty() || (!rhs_val.is_unpacked && !dynamic_cast<UnpackedConcatNode*>(nassign->rhs.get()) && !dynamic_cast<ConcatNode*>(nassign->rhs.get()) && !dynamic_cast<ReplicateNode*>(nassign->rhs.get()))) {
                if (mem.depth == 1) {
                    LogicVal w = LogicOps::cast_width(rhs_val, mem.word_width, false);
                    if (nassign->intra_delay > 0) {
                        engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, 0, w);
                    } else {
                        engine.scheduler.queue_nba_mem(scoped_mem_nba, 0, w);
                    }
                    return;
                }
            }
            if (elems.size() != mem.depth) {
                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                    std::to_string(elems.size()) + ") does not match target array size (" +
                    std::to_string(mem.depth) + ") per IEEE 1800-2023 section 10.10");
            }
            for (size_t i = 0; i < mem.depth; ++i) {
                LogicVal w = LogicOps::cast_width(elems[i], mem.word_width, false);
                if (nassign->intra_delay > 0) {
                    engine.scheduler.queue_delayed_nba_mem(engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp), scoped_mem_nba, i, w);
                } else {
                    engine.scheduler.queue_nba_mem(scoped_mem_nba, i, w);
                }
            }
            return;
        }

        std::string scoped_full = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
        size_t net_id = (size_t)-1;
        for (const auto& kv : bp.active_explicit_imports) {
            if (kv.first == target_name) {
                std::string qname = kv.second.first + "::" + kv.second.second;
                if (engine.net_map.count(qname)) {
                    net_id = engine.net_map.at(qname);
                    break;
                }
            }
        }
        if (net_id == (size_t)-1) {
            for (const auto& pkg : bp.active_wildcard_imports) {
                std::string qname = pkg + "::" + target_name;
                if (engine.net_map.count(qname)) {
                    net_id = engine.net_map.at(qname);
                    break;
                }
            }
        }
        if (net_id == (size_t)-1) {
            net_id = engine.get_net_id(bp.scope, target_name);
        }
        if (net_id == (size_t)-1) {
            for (const auto& kv : bp.module_explicit_imports) {
                if (kv.first == target_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.net_map.count(qname)) {
                        net_id = engine.net_map.at(qname);
                        break;
                    }
                }
            }
        }
        if (net_id == (size_t)-1) {
            for (const auto& pkg : bp.module_wildcard_imports) {
                std::string qname = pkg + "::" + target_name;
                if (engine.net_map.count(qname)) {
                    net_id = engine.net_map.at(qname);
                    break;
                }
            }
        }
        bool is_member = false;
        if (net_id == (size_t)-1 && !member_name.empty()) {
            net_id = engine.get_net_id(bp.scope, base_var);
            if (net_id != (size_t)-1) {
                is_member = true;
            } else {
                std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                if (engine.net_map.find(scoped_base) != engine.net_map.end()) {
                    net_id = engine.net_map.at(scoped_base);
                    is_member = true;
                } else if (engine.net_map.find(base_var) != engine.net_map.end()) {
                    net_id = engine.net_map.at(base_var);
                    is_member = true;
                } else {
                    for (const auto& pkg : bp.active_wildcard_imports) {
                        std::string qname = pkg + "::" + base_var;
                        if (engine.net_map.count(qname)) {
                            net_id = engine.net_map.at(qname);
                            is_member = true;
                            break;
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& kv : bp.active_explicit_imports) {
                            if (kv.first == base_var) {
                                std::string qname = kv.second.first + "::" + kv.second.second;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    is_member = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        if (net_id != (size_t)-1) {
            if (engine.netlist[net_id].has_procedural_assign) return;
            LogicVal rhs_val = eval_expr(nassign->rhs.get(), bp.scope);
            if (rhs_val.is_tagged_union) {
                rhs_val = pack_tagged_union_if_needed(rhs_val, engine.netlist[net_id].type_name, target_name, engine.netlist[net_id].width, bp.scope);
            }

            if (is_member) {
                std::string type_name = engine.netlist[net_id].type_name;
                if (type_name.empty()) {
                    std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                    if (engine.var_to_struct_type.find(scoped_base) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(scoped_base);
                    } else if (engine.var_to_struct_type.find(base_var) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(base_var);
                    } else if (engine.var_to_struct_type.find(engine.netlist[net_id].name) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(engine.netlist[net_id].name);
                    }
                }
                const PackedStructType* st = expr_eval.find_struct_type_by_member(type_name, member_name, engine.netlist[net_id].width, bp.scope);
                if (st) {
                    const StructMember* sm = st->get_member(member_name);
                    if (sm) {
                        LogicVal casted = LogicOps::cast_width(rhs_val, sm->width, sm->is_signed);
                        if (nassign->has_intra_event) {
                            size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);

                            if (trig_net_id != (size_t)-1) {
                                engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, net_id, casted, sm->offset, sm->width, true);
                            }
                        } else if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, net_id, casted, sm->offset, sm->width, true);
                        } else {
                            engine.scheduler.queue_nba(net_id, casted, sm->offset, sm->width, true);
                        }
                        return;
                    }
                }
                return;
            }

            if (nassign->bit_idx) {
                uint32_t d1_width = 1;
                std::string full_target_name = engine.netlist[net_id].name;
                auto it_vdm = engine.var_dimensions.find(full_target_name);
                if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(bp.scope.empty() ? nassign->target : (bp.scope + "." + nassign->target));
                if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(nassign->target);
                int64_t base_low = 0;
                if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    base_low = it_vdm->second.dimensions[0].low();
                    if (it_vdm->second.dimensions.size() > 1) {
                        uint32_t stride0 = 1;
                        for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                            stride0 *= (uint32_t)it_vdm->second.dimensions[k].size();
                        }
                        d1_width = stride0;
                    } else {
                        const PackedStructType* st = nullptr;
                        std::string tname = engine.netlist[net_id].type_name;
                        if (tname.empty()) {
                            if (engine.var_to_struct_type.count(full_target_name)) {
                                tname = engine.var_to_struct_type.at(full_target_name);
                            } else if (engine.var_to_struct_type.count(nassign->target)) {
                                tname = engine.var_to_struct_type.at(nassign->target);
                            }
                        }
                        if (!tname.empty()) {
                            std::string scoped_t = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                            if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                            else if (!engine.simple_types.count(scoped_t) && !engine.enum_types.count(scoped_t) && engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                        }
                        if (st && st->total_width > 0) {
                            d1_width = st->total_width;
                        }
                        if (d1_width == 1) {
                            uint32_t total_w = engine.netlist[net_id].width;
                            uint32_t d0_sz = (uint32_t)it_vdm->second.dimensions[0].size();
                            if (d0_sz > 0 && total_w > d0_sz && (total_w % d0_sz == 0)) {
                                d1_width = total_w / d0_sz;
                            }
                        }
                    }
                }
                LogicVal idx_v = eval_expr(nassign->bit_idx.get(), bp.scope);
                if (!idx_v.is_unknown()) {
                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                    int64_t signed_idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty() &&
                        it_vdm->second.dimensions[0].left < it_vdm->second.dimensions[0].right) {
                        signed_idx = it_vdm->second.dimensions[0].right - signed_idx;
                    } else if (base_low != 0 && signed_idx >= base_low) {
                        signed_idx -= base_low;
                    }
                    uint32_t elem_idx = (uint32_t)signed_idx;
                    if (nassign->bit_idx2) {
                        LogicVal idx_v2 = eval_expr(nassign->bit_idx2.get(), bp.scope);
                        if (!idx_v2.is_unknown()) {
                            uint32_t d2_width = 1;
                            int64_t base_low2 = 0;
                            if (it_vdm != engine.var_dimensions.end() && it_vdm->second.dimensions.size() > 1) {
                                base_low2 = it_vdm->second.dimensions[1].low();
                                if (it_vdm->second.dimensions.size() > 2) {
                                    uint32_t stride1 = 1;
                                    for (size_t k = 2; k < it_vdm->second.dimensions.size(); ++k) {
                                        stride1 *= (uint32_t)it_vdm->second.dimensions[k].size();
                                    }
                                    d2_width = stride1;
                                }
                            }
                            if (nassign->bit_lsb2) {
                                LogicVal lsb_v2 = eval_expr(nassign->bit_lsb2.get(), bp.scope);
                                if (!lsb_v2.is_unknown()) {
                                    if (nassign->is_plus_colon2) {
                                        uint32_t b_base = idx_v2.aval;
                                        slice_w = lsb_v2.aval;
                                        lsb = elem_idx * d1_width + b_base;
                                    } else if (nassign->is_minus_colon2) {
                                        slice_w = lsb_v2.aval;
                                        uint32_t b_base = idx_v2.aval;
                                        uint32_t b_lsb = (b_base >= slice_w - 1) ? (b_base - (slice_w - 1)) : 0;
                                        lsb = elem_idx * d1_width + b_lsb;
                                    } else {
                                        uint32_t b_msb = idx_v2.aval;
                                        uint32_t b_lsb = lsb_v2.aval;
                                        if (b_msb < b_lsb) std::swap(b_msb, b_lsb);
                                        slice_w = b_msb - b_lsb + 1;
                                        lsb = elem_idx * d1_width + b_lsb;
                                    }
                                }
                            } else {
                                int64_t signed_idx2 = idx_v2.is_signed ? idx_v2.to_signed() : (int64_t)idx_v2.aval;
                                if (base_low2 != 0 && signed_idx2 >= base_low2) signed_idx2 -= base_low2;
                                uint32_t elem_idx2 = (uint32_t)signed_idx2;
                                slice_w = d2_width;
                                lsb = elem_idx * d1_width + elem_idx2 * d2_width;
                            }
                        }
                    } else if (nassign->bit_lsb) {
                        LogicVal lsb_v = eval_expr(nassign->bit_lsb.get(), bp.scope);
                        if (!lsb_v.is_unknown()) {
                            if (nassign->is_plus_colon) {
                                lsb = idx_v.aval;
                                slice_w = lsb_v.aval;
                                msb = lsb + slice_w - 1;
                            } else if (nassign->is_minus_colon) {
                                slice_w = lsb_v.aval;
                                msb = idx_v.aval;
                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                            } else {
                                msb = idx_v.aval;
                                lsb = lsb_v.aval;
                                if (msb < lsb) std::swap(msb, lsb);
                                slice_w = msb - lsb + 1;
                            }
                            if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
                        }
                    } else {
                        if (d1_width > 1) {
                            lsb = elem_idx * d1_width;
                            slice_w = d1_width;
                            msb = lsb + slice_w - 1;
                        } else {
                            lsb = elem_idx;
                            slice_w = 1;
                            msb = lsb;
                        }
                    }
                    if (slice_w > 0) {
                        LogicVal casted_slice = LogicOps::cast_width(rhs_val, slice_w, false);
                        if (nassign->intra_delay > 0) {
                            uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                            engine.scheduler.queue_delayed_nba(wake_time, net_id, casted_slice, lsb, slice_w, true);
                        } else {
                            engine.scheduler.queue_nba(net_id, casted_slice, lsb, slice_w, true);
                        }
                        return;
                    }
                }
            }

            LogicVal casted = (engine.netlist[net_id].type_name == "string" || rhs_val.is_string ||
                               engine.netlist[net_id].type_name == "real" || engine.netlist[net_id].type_name == "shortreal")
                ? rhs_val
                : LogicOps::cast_width(rhs_val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed && rhs_val.is_signed);
            if (nassign->has_intra_event) {
                size_t trig_net_id = engine.get_net_id(bp.scope, nassign->intra_signal);

                if (trig_net_id != (size_t)-1) {
                    engine.scheduler.queue_intra_event_nba(trig_net_id, nassign->intra_edge, net_id, casted);
                }
            } else if (nassign->intra_delay > 0) {
                uint64_t wake_time = engine.get_sim_time() + scale_delay_ticks(nassign->intra_delay, bp);
                engine.scheduler.queue_delayed_nba(wake_time, net_id, casted);
            } else {
                engine.scheduler.queue_nba(net_id, casted);
            }
        }
        return;
    }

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
            return;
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
            return;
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
                    return;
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
                            return;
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
        return;
    }

    // IEEE 1800-2023 §10.6.1: Blocking Assignment
    if (auto assign = dynamic_cast<BlockingAssignNode*>(stmt)) {
        if (assign->stream_lhs) {
            execute_streaming_assign(assign->stream_lhs.get(), assign->rhs.get(), bp, false);
            return;
        }

        if (assign->intra_delay > 0) {
            return;
        }


        // FAST PATH: bound blocking assignment without bit-select or multi-target
        if (assign->is_bound && assign->cached_net_id != UINT32_MAX && !assign->bit_idx && assign->lhs_targets.size() == 1) {
            bool is_shadowed = false;
            if (!bp.active_wildcard_imports.empty() || !bp.active_explicit_imports.empty()) {
                is_shadowed = true;
            } else if (expr_eval.get_context().has_active_frame() && expr_eval.get_context().lookup_local(assign->lhs_targets[0])) {
                is_shadowed = true;
            } else if (!bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (it->local_frame.get_var(assign->lhs_targets[0])) { is_shadowed = true; break; }
                }
            } else if (dynamic_cast<ClassNewNode*>(assign->rhs.get())) {
                is_shadowed = true;
            } else if (dynamic_cast<TaggedUnionExprNode*>(assign->rhs.get())) {
                is_shadowed = true;
            }
            if (!is_shadowed) {
                uint32_t target_id = assign->cached_net_id;
                if (!engine.netlist[target_id].has_procedural_assign) {
                    const PackedStructType* assign_target_st = nullptr;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
            if (!assign->lhs_targets.empty()) {
                std::string tname = assign->lhs_targets[0];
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
                std::string type_name = local ? local->type_name : "";
                if (type_name.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, tname);
                    if (nid != (size_t)-1) {
                        type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(engine.netlist[nid].name)) type_name = engine.var_to_struct_type.at(engine.netlist[nid].name);
                            else if (engine.var_to_struct_type.count(tname)) type_name = engine.var_to_struct_type.at(tname);
                        }
                    }
                }
                if (type_name.empty()) {
                    std::string scoped_v = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                    if (engine.var_to_struct_type.count(scoped_v)) type_name = engine.var_to_struct_type.at(scoped_v);
                }
                if (!type_name.empty()) {
                    assign_target_st = expr_eval.find_struct_type(type_name, bp.scope);
                }
            }
        }
        LogicVal rhs_val = (assign_target_st && dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()))
            ? expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()), *assign_target_st, bp.scope)
            : eval_expr(assign->rhs.get(), bp.scope);
                    rhs_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, engine.netlist[target_id].width);
                    LogicVal old_v = engine.netlist[target_id].value;
                    LogicVal casted = (engine.netlist[target_id].type_name == "string" || rhs_val.is_string ||
                                       engine.netlist[target_id].type_name == "real" || engine.netlist[target_id].type_name == "shortreal")
                        ? rhs_val
                        : LogicOps::cast_width(rhs_val, engine.netlist[target_id].width, engine.netlist[target_id].is_signed && rhs_val.is_signed);
                    engine.netlist[target_id].set(casted);
                    if (target_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[target_id]) {
                            if (other_id != target_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(casted);
                            }
                        }
                    }
                    if (engine.netlist[target_id].value != old_v) {
                        engine.scheduler.notify_net_changed(target_id, &old_v);
                    }
                }
                return;
            }
        }

        const PackedStructType* assign_target_st = nullptr;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
            if (!assign->lhs_targets.empty()) {
                std::string tname = assign->lhs_targets[0];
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
                std::string type_name = local ? local->type_name : "";
                if (type_name.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, tname);
                    if (nid != (size_t)-1) {
                        type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(engine.netlist[nid].name)) type_name = engine.var_to_struct_type.at(engine.netlist[nid].name);
                            else if (engine.var_to_struct_type.count(tname)) type_name = engine.var_to_struct_type.at(tname);
                        }
                    }
                }
                if (type_name.empty()) {
                    std::string scoped_v = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                    if (engine.var_to_struct_type.count(scoped_v)) type_name = engine.var_to_struct_type.at(scoped_v);
                }
                if (!type_name.empty()) {
                    assign_target_st = expr_eval.find_struct_type(type_name, bp.scope);
                }
            }
        }
        LogicVal rhs_val = (assign_target_st && dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()))
            ? expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()), *assign_target_st, bp.scope)
            : eval_expr(assign->rhs.get(), bp.scope);

        if (rhs_val.is_tagged_union && !assign->lhs_targets.empty()) {
            std::string tname = assign->lhs_targets[0];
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
            std::string type_name = local ? local->type_name : "";
            uint32_t tw = local ? local->width : 0;
            if (type_name.empty()) {
                size_t nid = engine.get_net_id(bp.scope, tname);
                if (nid != (size_t)-1) {
                    type_name = engine.netlist[nid].type_name;
                    tw = engine.netlist[nid].width;
                }
            }
            rhs_val = pack_tagged_union_if_needed(rhs_val, type_name, tname, tw, bp.scope);
        }

        if (!assign->lhs_targets.empty()) {
            std::string target_name = assign->lhs_targets[0];
            auto colons = target_name.find("::");
            if (colons != std::string::npos) {
                std::string cls_type = target_name.substr(0, colons);
                std::string s_var = target_name.substr(colons + 2);
                engine.set_class_static_var(cls_type, s_var, rhs_val);
                return;
            }
            std::string base_var = target_name;
            std::string member_name = "";
            auto dot_pos = target_name.find('.');
            if (dot_pos != std::string::npos) {
                size_t direct_nid = engine.get_net_id(bp.scope, target_name);
                if (direct_nid == (size_t)-1) {
                    base_var = target_name.substr(0, dot_pos);
                    member_name = target_name.substr(dot_pos + 1);
                }
            }
            if (!member_name.empty()) {
                size_t cb_id = engine.get_clocking_block_id(base_var, bp.scope);
                if (cb_id != (size_t)-1) {
                    auto& cb = engine.clocking_blocks[cb_id];
                    auto sig_it = cb.signals.find(member_name);
                    if (sig_it != cb.signals.end()) {
                        if (sig_it->second.direction == "input") {
                            throw std::runtime_error("[CAS-DTINPCIL] Attempted to drive input clocking block signal '" + member_name + "' per IEEE 1800-2023 section 14.16");
                        }
                        size_t target_net_id = sig_it->second.net_id;
                        if (target_net_id != (size_t)-1) {
                            LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                            uint64_t skew_ticks = sig_it->second.skew_ticks;
                            if (cb.fired_in_time_slot) {
                                if (skew_ticks == 0) {
                                    engine.scheduler.queue_nba(target_net_id, casted);
                                } else {
                                    uint64_t wake_time = engine.scheduler.get_sim_time() + skew_ticks;
                                    engine.scheduler.queue_delayed_nba(wake_time, target_net_id, casted);
                                }
                            } else {
                                cb.pending_drives.push_back({target_net_id, casted, skew_ticks});
                            }
                            return;
                        }
                    }
                }
            }
        }

        if (assign->lhs_targets.size() > 1) {
            int shift = 0;
            for (int i = (int)assign->lhs_targets.size() - 1; i >= 0; --i) {
                std::string target_name = assign->lhs_targets[i];
                ExpressionNode* target_expr = (i < (int)assign->lhs_target_exprs.size()) ? assign->lhs_target_exprs[i].get() : nullptr;
                uint32_t slice_offset = 0;
                uint32_t slice_width = 0;
                bool is_sliced = false;

                if (auto inode = dynamic_cast<IndexSelectNode*>(target_expr)) {
                    target_name = inode->name;
                    if (inode->is_part_select) {
                        uint64_t msb = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t lsb = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)std::min(msb, lsb);
                        slice_width = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        is_sliced = true;
                    } else if (inode->is_plus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)base;
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->is_minus_colon) {
                        uint64_t base = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        uint64_t w = eval_expr(inode->lsb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)(base >= w ? (base - w + 1) : 0);
                        slice_width = (uint32_t)w;
                        is_sliced = true;
                    } else if (inode->msb_expr) {
                        uint64_t b_idx = eval_expr(inode->msb_expr.get(), bp.scope).aval;
                        slice_offset = (uint32_t)b_idx;
                        slice_width = 1;
                        is_sliced = true;
                    }
                }

                LocalVar* local = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    local = expr_eval.get_context().lookup_local(target_name);
                }
                if (!local && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        local = it->local_frame.get_var(target_name);
                        if (local) break;
                    }
                }
                if (local) {
                    uint32_t width = is_sliced ? slice_width : local->width;
                    LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                    if (is_sliced) {
                        local->value.deposit_slice(slice_offset, slice_width, piece);
                    } else {
                        local->value = piece;
                    }
                    if (local->type_name == "bit" || local->type_name == "int" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint") {
                        local->value.bval = 0;
                        if (!local->value.wide_bval.empty()) {
                            std::fill(local->value.wide_bval.begin(), local->value.wide_bval.end(), 0ULL);
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                    shift += width;
                } else {
                    size_t net_id = (size_t)-1;
                    for (const auto& kv : bp.active_explicit_imports) {
                        if (kv.first == target_name) {
                            std::string qname = kv.second.first + "::" + kv.second.second;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.active_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        net_id = engine.get_net_id(bp.scope, target_name);
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& kv : bp.module_explicit_imports) {
                            if (kv.first == target_name) {
                                std::string qname = kv.second.first + "::" + kv.second.second;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    break;
                                }
                            }
                        }
                    }
                    if (net_id == (size_t)-1) {
                        for (const auto& pkg : bp.module_wildcard_imports) {
                            std::string qname = pkg + "::" + target_name;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                    if (net_id != (size_t)-1) {
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        uint32_t width = is_sliced ? slice_width : engine.netlist[target_id].width;
                        if (!engine.netlist[target_id].has_procedural_assign) {
                            LogicVal old_v = engine.netlist[target_id].value;
                            LogicVal piece = (rhs_val.is_real || rhs_val.is_string) ? rhs_val : rhs_val.extract_slice(shift, width);
                            if (is_sliced) {
                                LogicVal new_v = old_v;
                                new_v.deposit_slice(slice_offset, slice_width, piece);
                                engine.netlist[target_id].set(new_v);
                            } else {
                                engine.netlist[target_id].set(piece);
                            }
                            if (target_id < engine.alias_members.size()) {
                                for (size_t other_id : engine.alias_members[target_id]) {
                                    if (other_id != target_id && other_id < engine.netlist.size()) {
                                        engine.netlist[other_id].set(engine.netlist[target_id].value);
                                    }
                                }
                            }
                            if (engine.netlist[target_id].value != old_v) {
                                engine.scheduler.notify_net_changed(target_id, &old_v);
                            }
                        }
                        shift += width;
                    } else {
                        shift += is_sliced ? slice_width : 32;
                    }
                }
            }
            return;
        } else {
            std::string target_name = assign->lhs_targets[0];
            auto colons = target_name.find("::");
            if (colons != std::string::npos) {
                std::string cls_type = target_name.substr(0, colons);
                std::string s_var = target_name.substr(colons + 2);
                engine.set_class_static_var(cls_type, s_var, rhs_val);
                return;
            }
            std::string base_var = target_name;
            std::string member_name = "";
            auto dot_pos = target_name.find('.');
            if (dot_pos != std::string::npos) {
                size_t direct_nid = engine.get_net_id(bp.scope, target_name);
                if (direct_nid == (size_t)-1) {
                    base_var = target_name.substr(0, dot_pos);
                    member_name = target_name.substr(dot_pos + 1);
                }
            }

            LocalVar* local = nullptr;
            if (expr_eval.get_context().has_active_frame()) {
                if (assign->bit_idx) {
                    LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                    if (!idx_v.is_unknown()) {
                        std::string elem_name = base_var + "[" + std::to_string(idx_v.aval) + "]";
                        local = expr_eval.get_context().lookup_local(elem_name);
                    }
                }
                if (!local) local = expr_eval.get_context().lookup_local(base_var);
            }
            if (!local && !bp.call_stack.empty()) {
                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                    if (assign->bit_idx) {
                        LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_v.is_unknown()) {
                            std::string elem_name = base_var + "[" + std::to_string(idx_v.aval) + "]";
                            local = it->local_frame.get_var(elem_name);
                            if (local) break;
                        }
                    }
                    local = it->local_frame.get_var(base_var);
                    if (local) break;
                }
            }

            if (auto new_node = dynamic_cast<ClassNewNode*>(assign->rhs.get())) {
                bool is_sem = (local && local->is_semaphore);
                if (!is_sem) {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_semaphore) is_sem = true;
                }
                if (!is_sem && engine.is_semaphore(target_name, bp.scope)) is_sem = true;
                if (!is_sem && new_node->class_type_name == "semaphore") is_sem = true;
                if (is_sem) {
                    int keys = 0;
                    if (!new_node->args.empty()) {
                        LogicVal kval = eval_expr(new_node->args[0].get(), bp.scope);
                        keys = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    auto sobj = engine.allocate_semaphore(keys);
                    sobj->name = target_name;
                    LogicVal handle_val(64, sobj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return;
                }

                bool is_mbx = (local && local->is_mailbox);
                if (!is_mbx) {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_mailbox) is_mbx = true;
                }
                if (!is_mbx && engine.is_mailbox(target_name, bp.scope)) is_mbx = true;
                if (!is_mbx && new_node->class_type_name == "mailbox") is_mbx = true;
                if (is_mbx) {
                    int bound = 0;
                    if (!new_node->args.empty()) {
                        LogicVal bval = eval_expr(new_node->args[0].get(), bp.scope);
                        bound = bval.is_unknown() ? 0 : (int)bval.aval;
                    }
                    auto mobj = engine.allocate_mailbox(bound);
                    mobj->name = target_name;
                    LogicVal handle_val(64, mobj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return;
                }

                std::string cg_type = "";
                if (local && local->is_covergroup_handle) {
                    cg_type = local->covergroup_type_name;
                } else {
                    size_t nid = engine.get_net_id(bp.scope, target_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                        cg_type = engine.get_covergroup_type(target_name, bp.scope);
                    }
                }
                if (!cg_type.empty()) {
                    auto inst = engine.allocate_covergroup_instance(cg_type, bp.scope, new_node->args, [&](ExpressionNode* e) {
                        return this->eval_expr(e, bp.scope);
                    });
                    LogicVal handle_val(64, inst->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return;
                }
                std::string class_type = "";
                if (local && local->is_class_handle) {
                    class_type = local->class_type_name;
                } else if (!member_name.empty()) {
                    ClassObject* cl_parent = nullptr;
                    if (local && local->is_class_handle) {
                        cl_parent = engine.get_class_object(local->value.aval).get();
                    } else if (expr_eval.get_current_this()) {
                        cl_parent = expr_eval.get_current_this();
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, base_var);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            cl_parent = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                    if (cl_parent && cl_parent->class_def) {
                        if (const auto* mv = cl_parent->class_def->find_member_var(member_name)) {
                            if (mv->is_class_handle) {
                                class_type = mv->class_type_name;
                            }
                        }
                    }
                } else {
                    class_type = engine.get_class_type(target_name, bp.scope);
                }
                if (class_type.empty() && expr_eval.get_current_this() && expr_eval.get_current_this()->class_def) {
                    if (const auto* mv = expr_eval.get_current_this()->class_def->find_member_var(target_name)) {
                        if (mv->is_class_handle) {
                            class_type = mv->class_type_name;
                        }
                    }
                }
                if (class_type.empty() && !new_node->class_type_name.empty()) {
                    class_type = new_node->class_type_name;
                }
                if (!class_type.empty()) {
                    auto obj = engine.allocate_class_object(class_type);
                    bool is_shallow_copy = false;
                    if (new_node->is_shallow_copy && new_node->args.size() == 1 && new_node->arg_names.empty()) {
                        LogicVal arg_v = eval_expr(new_node->args[0].get(), bp.scope);
                        if (arg_v.aval == 0) {
                            throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: shallow copy of null class handle per IEEE 1800-2023 section 8.7");
                        }
                        auto src_obj = engine.get_class_object(arg_v.aval);
                        if (src_obj) {
                            obj->properties = src_obj->properties;
                            obj->dynamic_arrays = src_obj->dynamic_arrays;
                            obj->virtual_interfaces = src_obj->virtual_interfaces;
                            is_shallow_copy = true;
                        }
                    }
                    if (!is_shallow_copy) {
                        FunctionNode* ctor = obj->class_def ? obj->class_def->get_constructor() : nullptr;
                        if (ctor) {
                            size_t n_inputs = ctor->inputs.size();
                            size_t max_args = std::max(n_inputs, new_node->args.size());
                            std::vector<LogicVal> arg_vals;
                            for (size_t i = 0; i < max_args; ++i) {
                                if (i < new_node->args.size() && new_node->args[i]) {
                                    arg_vals.push_back(eval_expr(new_node->args[i].get(), bp.scope));
                                } else if (i < n_inputs && ctor->inputs[i].default_value) {
                                    arg_vals.push_back(eval_expr(ctor->inputs[i].default_value.get(), bp.scope));
                                } else {
                                    arg_vals.push_back(LogicVal::make_x(i < n_inputs && ctor->inputs[i].width > 0 ? ctor->inputs[i].width : 32));
                                }
                            }
                            LogicVal dummy;
                            expr_eval.eval_class_method(obj.get(), ctor, arg_vals, dummy);
                        }
                    }
                    LogicVal handle_val(64, obj->handle_id, 0);
                    if (local) {
                        local->value = handle_val;
                    } else if (!member_name.empty()) {
                        ClassObject* cl_parent = nullptr;
                        if (expr_eval.get_current_this()) cl_parent = expr_eval.get_current_this();
                        else {
                            size_t nid = engine.get_net_id(bp.scope, base_var);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                                cl_parent = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                        if (cl_parent) {
                            cl_parent->set_property(member_name, handle_val);
                        }
                    } else if (assign->bit_idx) {
                        ClassObject* cur_this = expr_eval.get_current_this();
                        if (cur_this) {
                            std::string prop_key = target_name;
                            if (assign->bit_idx) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx.get(), bp.scope).aval) + "]";
                            }
                            if (assign->bit_idx2) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx2.get(), bp.scope).aval) + "]";
                            }
                            for (const auto& ei : assign->extra_indices) {
                                if (ei) prop_key += "[" + std::to_string(eval_expr(ei.get(), bp.scope).aval) + "]";
                            }
                            cur_this->set_property(prop_key, handle_val);
                            return;
                        }
                        std::string scoped_mem = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
                        if (engine.memory_map.find(scoped_mem) == engine.memory_map.end()) scoped_mem = target_name;
                if (engine.memory_map.find(scoped_mem) != engine.memory_map.end()) {
                            auto& mem = engine.memory_map.at(scoped_mem);
                            std::vector<ExpressionNode*> mem_indices;
                            if (assign->bit_idx) mem_indices.push_back(assign->bit_idx.get());
                            if (assign->bit_idx2) mem_indices.push_back(assign->bit_idx2.get());
                            for (const auto& ei : assign->extra_indices) if (ei) mem_indices.push_back(ei.get());

                            size_t U = (mem.unpacked_dims_count > 0) ? mem.unpacked_dims_count : 1;
                            size_t num_u = std::min(U, mem_indices.size());
                            uint32_t linear_addr = 0;
                            bool addr_unknown = false;
                            std::vector<uint32_t> u_strides(U, 1);
                            if (U <= 1) {
                                if (!mem_indices.empty()) {
                                    LogicVal iv = eval_expr(mem_indices[0], bp.scope);
                                    if (iv.is_unknown()) addr_unknown = true;
                                    else linear_addr = (uint32_t)mem.to_word_offset((int64_t)iv.aval);
                                }
                            } else {
                                for (int k = (int)U - 2; k >= 0; --k) {
                                    u_strides[k] = u_strides[k + 1] * (uint32_t)mem.dimensions[k + 1].size();
                                }
                                for (size_t d = 0; d < num_u; ++d) {
                                    LogicVal iv = eval_expr(mem_indices[d], bp.scope);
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
                            if (!addr_unknown && linear_addr < mem.words.size()) {
                                mem.words[linear_addr] = handle_val; mem.change_counter++;
                            }
                        }
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, target_name);
                        if (nid != (size_t)-1) {
                            engine.netlist[nid].set(handle_val);
                        }
                    }
                    return;
                }
            }

            if (!member_name.empty()) {
                VirtualInterfaceHandle vif = engine.lookup_virtual_interface(base_var, bp.scope, expr_eval.get_current_this(), &bp);
                if (vif.is_valid_vif) {
                    size_t target_net_id = engine.resolve_vif_net_id(vif, member_name);
                    if (target_net_id != (size_t)-1) {
                        LogicVal casted = LogicOps::cast_width(rhs_val, engine.netlist[target_net_id].width, engine.netlist[target_net_id].is_signed);
                        engine.netlist[target_net_id].set(casted);
                        return;
                    }
                }

                ClassObject* obj = nullptr;
                if (base_var == "this" || base_var == "super") {
                    obj = expr_eval.get_current_this();
                } else {
                    LocalVar* h_local = nullptr;
                    if (expr_eval.get_context().has_active_frame()) h_local = expr_eval.get_context().lookup_local(base_var);
                    if (!h_local && !bp.call_stack.empty()) {
                        for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                            h_local = it->local_frame.get_var(base_var);
                            if (h_local) break;
                        }
                    }
                    if (h_local && !member_name.empty()) {
                        const PackedStructType* st = expr_eval.find_struct_type_by_member(h_local->type_name, member_name, h_local->width, bp.scope);
                        if (!st) st = expr_eval.find_struct_type_by_member("", member_name, h_local->width, bp.scope);
                        if (!st) st = expr_eval.find_struct_type(h_local->type_name, bp.scope);
                        if (st) {
                            const StructMember* sm = st->get_member(member_name);
                            if (sm) {
                                LogicVal ext_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, sm->width);
                                h_local->value.deposit_slice(sm->offset, sm->width, ext_val);
                                return;
                            }
                        }
                    }
                    if (h_local && h_local->is_class_handle) {
                        obj = engine.get_class_object(h_local->value.aval).get();
                        if (!obj) {
                            std::string ctype = h_local->class_type_name;
                            auto it_cls = engine.class_defs.find(ctype);
                            if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                                engine.set_class_static_var(ctype, member_name, rhs_val);
                                return;
                            }
                            throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle per IEEE 1800-2023 section 8.4");
                        }
                    } else {
                        size_t nid = engine.get_net_id(bp.scope, base_var);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            if (!obj) {
                                std::string ctype = engine.netlist[nid].type_name;
                                auto it_cls = engine.class_defs.find(ctype);
                                if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                                    engine.set_class_static_var(ctype, member_name, rhs_val);
                                    return;
                                }
                                throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle per IEEE 1800-2023 section 8.4");
                            }
                        }
                    }
                }
                if (obj) {
                    if (obj->class_def && obj->class_def->has_static_member(member_name)) {
                        engine.set_class_static_var(obj->class_type_name, member_name, rhs_val);
                        return;
                    }
                    if (engine.is_virtual_interface_handle(rhs_val.aval)) {
                        obj->set_virtual_interface(member_name, engine.get_vif_handle(rhs_val.aval));
                    }
                    bool is_da = obj->has_dynamic_array(member_name);
                    if (!is_da && obj->class_def) {
                        if (const auto* mv = obj->class_def->find_member_var(member_name)) {
                            if (mv->is_dynamic_array) is_da = true;
                        }
                    }
                    if (!is_da && dynamic_cast<NewArrayNode*>(assign->rhs.get())) {
                        is_da = true;
                    }
                    if (is_da) {
                        // Fall through to dynamic array handling below
                    } else {
                        obj->set_property(member_name, rhs_val);
                        return;
                    }
                }
            }

            if (member_name.empty()) {
                if (local && (local->is_virtual_interface || (local->type_name.rfind("virtual", 0) == 0))) {
                    local->is_virtual_interface = true;
                    local->value = rhs_val;
                    local->vif_handle = rhs_val.aval;
                    return;
                }
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_virtual_interface(base_var)) {
                    expr_eval.get_current_this()->set_property(base_var, rhs_val);
                    if (engine.is_virtual_interface_handle(rhs_val.aval)) {
                        expr_eval.get_current_this()->set_virtual_interface(base_var, engine.get_vif_handle(rhs_val.aval));
                    }
                    return;
                }
            }

            if (member_name.empty() && !local) {
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->class_def && expr_eval.get_current_this()->class_def->has_static_member(base_var)) {
                    engine.set_class_static_var(expr_eval.get_current_this()->class_type_name, base_var, rhs_val);
                    return;
                }
                if (expr_eval.get_current_class_def() && expr_eval.get_current_class_def()->has_static_member(base_var)) {
                    std::string cname = !expr_eval.get_current_class_type().empty() ? expr_eval.get_current_class_type() : expr_eval.get_current_class_def()->name;
                    engine.set_class_static_var(cname, base_var, rhs_val);
                    return;
                }
                if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(base_var)) {
                    // fall through to dynamic array handling below
                } else if (expr_eval.get_current_this() && expr_eval.get_current_this()->has_property(base_var)) {
                    if (assign->bit_idx) {
                        if (expr_eval.get_current_this()->class_def) {
                            const auto* mv = expr_eval.get_current_this()->class_def->find_member_var(base_var);
                            if (mv && !mv->unpacked_dimensions.empty()) {
                                std::string prop_key = base_var;
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx.get(), bp.scope).aval) + "]";
                                if (assign->bit_idx2) {
                                    prop_key += "[" + std::to_string(eval_expr(assign->bit_idx2.get(), bp.scope).aval) + "]";
                                }
                                for (const auto& ei : assign->extra_indices) {
                                    if (ei) prop_key += "[" + std::to_string(eval_expr(ei.get(), bp.scope).aval) + "]";
                                }
                                expr_eval.get_current_this()->set_property(prop_key, rhs_val);
                                return;
                            } else if (mv) {
                                LogicVal cur = expr_eval.get_current_this()->get_property(base_var);
                                LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    if (assign->bit_lsb) {
                                        LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                                        if (assign->is_plus_colon) {
                                            lsb = msb_val.aval;
                                            slice_w = lsb_val.aval;
                                        } else if (assign->is_minus_colon) {
                                            slice_w = lsb_val.aval;
                                            lsb = (msb_val.aval >= slice_w - 1) ? (msb_val.aval - (slice_w - 1)) : 0;
                                        } else {
                                            msb = msb_val.aval;
                                            lsb = lsb_val.aval;
                                            if (msb < lsb) std::swap(msb, lsb);
                                            slice_w = msb - lsb + 1;
                                        }
                                    } else {
                                        lsb = msb_val.aval;
                                        slice_w = 1;
                                    }
                                    cur.deposit_slice(lsb, slice_w, rhs_val);
                                    expr_eval.get_current_this()->set_property(base_var, cur);
                                    return;
                                }
                            }
                        }
                    } else {
                        expr_eval.get_current_this()->set_property(base_var, rhs_val);
                        return;
                    }
                }
            }

            if (local) {
                if (!member_name.empty()) {
                    const PackedStructType* st = expr_eval.find_struct_type_by_member(local->type_name, member_name, local->width, bp.scope);
                    if (st) {
                        const StructMember* sm = st->get_member(member_name);
                        if (sm) {
                            LogicVal ext_val = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, sm->width);
                            local->value.deposit_slice(sm->offset, sm->width, ext_val);
                            return;
                        }
                    }
                    return;
                }
                if (local->is_associative_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (local->assoc_array_data.is_string_key) {
                                local->assoc_array_data.set(idx_val.to_ascii_string(), rhs_val);
                            } else {
                                uint64_t key = idx_val.aval;
                                if (local->assoc_array_data.key_width < 64 && local->assoc_array_data.key_width > 0) {
                                    key &= ((1ULL << local->assoc_array_data.key_width) - 1);
                                }
                                local->assoc_array_data.set(key, rhs_val);
                            }
                        }
                        return;
                    } else if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    local->assoc_array_data.has_default_val = true;
                                    local->assoc_array_data.default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                        return;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        AssociativeArrayObject* src_assoc = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_associative_array) src_assoc = &loc->assoc_array_data;
                        }
                        if (!src_assoc && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_associative_array) {
                                    src_assoc = &loc->assoc_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_assoc) src_assoc = engine.get_assoc_array(src_id->name, bp.scope);
                        if (src_assoc) {
                            local->assoc_array_data.elements = src_assoc->elements;
                            local->assoc_array_data.str_elements = src_assoc->str_elements;
                            return;
                        }
                    }
                }
                if (local->is_queue) {
                    if (assign->bit_idx) {
                        expr_eval.queue_dollar_stack.push_back((int64_t)local->queue_data.size() - 1);
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        expr_eval.queue_dollar_stack.pop_back();
                        if (!idx_val.is_unknown()) {
                            int64_t idx = idx_val.to_signed();
                            local->queue_data.set_elem(idx, rhs_val);
                        }
                        return;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        local->queue_data.elements.clear();
                        for (const auto& el : elems) {
                            if (local->queue_data.max_bound >= 0 && (int64_t)local->queue_data.elements.size() > local->queue_data.max_bound) break;
                            local->queue_data.elements.push_back(local->queue_data.cast_elem(el));
                        }
                        return;
                    }
                }
                if (local->is_dynamic_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            local->dyn_array_data.set_elem(idx, rhs_val);
                        }
                        return;
                    } else if (auto new_arr = dynamic_cast<NewArrayNode*>(assign->rhs.get())) {
                        LogicVal sz_val = eval_expr(new_arr->size_expr.get(), bp.scope);
                        int64_t sz = sz_val.is_unknown() ? 0 : (int64_t)sz_val.aval;
                        if (sz < 0) sz = 0;
                        if (new_arr->copy_source_expr) {
                            DynamicArrayObject* src_da = nullptr;
                            if (auto src_id = dynamic_cast<IdentifierNode*>(new_arr->copy_source_expr.get())) {
                                if (expr_eval.get_context().has_active_frame()) {
                                    LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                                    if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                                }
                                if (!src_da && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* loc = it->local_frame.get_var(src_id->name);
                                        if (loc && loc->is_dynamic_array) {
                                            src_da = &loc->dyn_array_data;
                                            break;
                                        }
                                    }
                                }
                                if (!src_da) {
                                    src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                                }
                            }
                            if (src_da) {
                                local->dyn_array_data.resize_and_copy((size_t)sz, *src_da);
                            } else if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                                local->dyn_array_data.allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                    local->dyn_array_data.set_elem(i, eval_expr(uc->elements[i].get(), bp.scope));
                                }
                            } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                                local->dyn_array_data.allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                    local->dyn_array_data.set_elem(i, eval_expr(cat->elements[i].get(), bp.scope));
                                }
                            } else {
                                local->dyn_array_data.allocate((size_t)sz);
                                LogicVal init_val = eval_expr(new_arr->copy_source_expr.get(), bp.scope);
                                for (size_t i = 0; i < (size_t)sz; ++i) {
                                    local->dyn_array_data.set_elem(i, init_val);
                                }
                            }
                        } else {
                            local->dyn_array_data.allocate((size_t)sz);
                        }
                        return;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                        }
                        if (!src_da && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_dynamic_array) {
                                    src_da = &loc->dyn_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_da) {
                            src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                        }
                        if (src_da) {
                            local->dyn_array_data.resize_and_copy(src_da->size(), *src_da);
                            return;
                        }
                    } else if (auto src_ma = dynamic_cast<MemberAccessNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        ClassObject* src_cl = nullptr;
                        if (src_ma->var_name == "this" && expr_eval.get_current_this()) {
                            src_cl = expr_eval.get_current_this();
                        }
                        if (!src_cl && expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_ma->var_name);
                            if (loc && loc->is_class_handle && loc->value.aval != 0) {
                                src_cl = engine.get_class_object(loc->value.aval).get();
                            }
                        }
                        if (!src_cl && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_ma->var_name);
                                if (loc && loc->is_class_handle && loc->value.aval != 0) {
                                    src_cl = engine.get_class_object(loc->value.aval).get();
                                    break;
                                }
                            }
                        }
                        if (!src_cl) {
                            size_t nid = engine.get_net_id(bp.scope, src_ma->var_name);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                                src_cl = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                        if (src_cl && src_cl->has_dynamic_array(src_ma->member_name)) {
                            src_da = src_cl->get_dynamic_array(src_ma->member_name);
                        }
                        if (src_da) {
                            local->dyn_array_data.resize_and_copy(src_da->size(), *src_da);
                            return;
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<MethodCallNode*>(assign->rhs.get()) || dynamic_cast<FunctionCallNode*>(assign->rhs.get()) || dynamic_cast<IndexSelectNode*>(assign->rhs.get()) || dynamic_cast<IdentifierNode*>(assign->rhs.get()) || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            uint32_t ew = local->dyn_array_data.elem_width;
                            bool is_s = local->dyn_array_data.is_signed;
                            for (auto& el : elems) {
                                if (!el.is_string) {
                                    el = LogicOps::cast_width(el, ew, is_s);
                                }
                            }
                            local->dyn_array_data.elements = std::move(elems);
                            local->dyn_array_data.storage = nullptr;
                            return;
                        }
                    }
                } else if (local->is_unpacked_array) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            int64_t rel_idx = idx - local->arr_start_idx;
                            if (rel_idx >= 0 && (size_t)rel_idx < local->unpacked_elements.size()) {
                                if (assign->bit_idx2) {
                                    LogicVal msb_val = eval_expr(assign->bit_idx2.get(), bp.scope);
                                    if (!msb_val.is_unknown()) {
                                        uint32_t msb = 0, lsb = 0, slice_w = 0;
                                        if (assign->bit_lsb2) {
                                            LogicVal lsb_val = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                            if (assign->is_plus_colon2) {
                                                lsb = msb_val.aval;
                                                slice_w = lsb_val.aval;
                                                msb = lsb + slice_w - 1;
                                            } else if (assign->is_minus_colon2) {
                                                slice_w = lsb_val.aval;
                                                msb = msb_val.aval;
                                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                            } else {
                                                msb = msb_val.aval;
                                                lsb = lsb_val.aval;
                                                if (msb < lsb) std::swap(msb, lsb);
                                                slice_w = msb - lsb + 1;
                                            }
                                        } else {
                                            lsb = msb_val.aval;
                                            slice_w = 1;
                                            msb = lsb;
                                        }
                                        local->unpacked_elements[rel_idx].deposit_slice(lsb, slice_w, rhs_val);
                                    }
                                } else {
                                    local->unpacked_elements[rel_idx] = LogicOps::cast_width(rhs_val, local->elem_width, local->is_signed);
                                }
                            }
                            std::string elem_vname = base_var + "[" + std::to_string(idx) + "]";
                            if (expr_eval.get_context().has_active_frame()) {
                                LocalVar* elem_lv = expr_eval.get_context().lookup_local(elem_vname);
                                if (elem_lv) elem_lv->value = rhs_val;
                            }
                            if (!bp.call_stack.empty()) {
                                for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                    LocalVar* elem_lv = it->local_frame.get_var(elem_vname);
                                    if (elem_lv) { elem_lv->value = rhs_val; break; }
                                }
                            }
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            if (elems.size() != local->unpacked_elements.size()) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(local->unpacked_elements.size()) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                                local->unpacked_elements[i] = LogicOps::cast_width(elems[i], local->elem_width, local->is_signed);
                            }
                        } else {
                            for (size_t i = 0; i < local->unpacked_elements.size(); ++i) {
                                uint32_t ew = local->elem_width;
                                uint32_t shift = (uint32_t)((local->unpacked_elements.size() - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (rhs_val.aval >> shift) & mask;
                                uint64_t b = (rhs_val.bval >> shift) & mask;
                                local->unpacked_elements[i] = LogicVal(ew, a, b, local->is_signed);
                            }
                        }
                        local->value = rhs_val;
                    }
                    return;
                } else if (assign->bit_idx && !local->is_class_handle) {
                    std::string bop = "";
                    if (assign->op != "=" && !assign->op.empty()) {
                        bop = assign->op;
                        if (bop.back() == '=') bop.pop_back();
                    }
                    if (assign->bit_lsb) {
                        LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                        if (!msb_val.is_unknown() && !lsb_val.is_unknown()) {
                            uint32_t msb = 0, lsb = 0, slice_w = 0;
                            if (assign->is_plus_colon) {
                                lsb = msb_val.aval;
                                slice_w = lsb_val.aval;
                                if (slice_w == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6");
                                msb = lsb + slice_w - 1;
                            } else if (assign->is_minus_colon) {
                                slice_w = lsb_val.aval;
                                if (slice_w == 0) throw std::runtime_error("Indexed part-select width must be greater than zero per IEEE 1800-2023 7.4.6");
                                msb = msb_val.aval;
                                lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                            } else {
                                msb = msb_val.aval;
                                lsb = lsb_val.aval;
                                if (msb < lsb) std::swap(msb, lsb);
                                slice_w = msb - lsb + 1;
                            }
                            if (!bop.empty()) {
                                LogicVal cur_slice = local->value.extract_slice(lsb, slice_w);
                                rhs_val = expr_eval.eval_binary_op(bop, cur_slice, rhs_val);
                            }
                            local->value.deposit_slice(lsb, slice_w, rhs_val);
                        }
                    } else {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (local->value.is_string || local->type_name == "string") {
                                int64_t s_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                if (s_idx >= 0 && (size_t)s_idx < local->value.str_val.size()) {
                                    char ch = (char)(rhs_val.aval & 0xFF);
                                if (ch != 0) {
                                    local->value.str_val[s_idx] = ch;
                                }
                                }
                            } else {
                                if (!bop.empty()) {
                                    LogicVal cur_slice = local->value.extract_slice(idx_val.aval, 1);
                                    rhs_val = expr_eval.eval_binary_op(bop, cur_slice, rhs_val);
                                }
                                local->value.deposit_slice(idx_val.aval, 1, rhs_val);
                            }
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                } else {
                    if (local->is_class_handle) {
                        if (rhs_val.aval != 0) {
                            auto rhs_obj = engine.get_class_object(rhs_val.aval);
                            if (rhs_obj && !rhs_obj->is_instance_of(local->class_type_name)) {
                                throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + local->class_type_name + "' per IEEE 1800-2023 section 8.26");
                            }
                        }
                        if (local->value != rhs_val) {
                            local->value = rhs_val;
                            local->change_counter++;
                        }
                    } else if (local->type_name == "string" || local->type_name == "string_t" || rhs_val.is_string) {
                        if (local->value != rhs_val) {
                            local->value = rhs_val;
                            local->change_counter++;
                        }
                    } else if (local->type_name == "real" || local->type_name == "shortreal" || local->type_name == "real_t" || local->type_name == "shortreal_t" || rhs_val.is_real) {
                        LogicVal rv = LogicVal::make_real(rhs_val.to_real());
                        if (local->value != rv) {
                            local->value = rv;
                            local->change_counter++;
                        }
                    } else {
                        LogicVal cv = LogicOps::cast_width(rhs_val, local->width, local->is_signed);
                        if ((local->is_2state || local->type_name == "bit" || local->type_name == "byte" || local->type_name == "shortint" || local->type_name == "longint" || local->type_name == "int") && !rhs_val.is_queue_empty_pop) {
                            cv.coerce_to_2state();
                        }
                        if (local->value != cv) {
                            local->value = cv;
                            local->change_counter++;
                        }
                    }
                    if (local->is_static && !local->static_key.empty()) {
                        engine.procedural_static_vars[local->static_key] = local->value;
                    }
                }
            } else {
                std::string scoped_full = bp.scope.empty() ? target_name : (bp.scope + "." + target_name);
                QueueObject* q = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_queue) q = &local->queue_data;
                }
                if (!q && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_queue) {
                            q = &local->queue_data;
                            break;
                        }
                    }
                }
                if (!q) {
                    q = engine.get_queue(target_name, bp.scope);
                }
                if (q) {
                    if (assign->bit_idx) {
                        expr_eval.queue_dollar_stack.push_back((int64_t)q->size() - 1);
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        expr_eval.queue_dollar_stack.pop_back();
                        if (!idx_val.is_unknown()) {
                            int64_t idx = idx_val.to_signed();
                            q->set_elem(idx, rhs_val);
                        }
                        return;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        q->elements.clear();
                        for (const auto& el : elems) {
                            if (q->max_bound >= 0 && (int64_t)q->elements.size() > q->max_bound) break;
                            q->elements.push_back(q->cast_elem(el));
                        }
                        return;
                    }
                }
                DynamicArrayObject* da = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_dynamic_array) da = &local->dyn_array_data;
                }
                if (!da && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_dynamic_array) {
                            da = &local->dyn_array_data;
                            break;
                        }
                    }
                }
                std::string base_var = target_name;
                std::string member_name = "";
                auto dot_pos = target_name.find('.');
                if (dot_pos != std::string::npos) {
                    base_var = target_name.substr(0, dot_pos);
                    member_name = target_name.substr(dot_pos + 1);
                }
                if (!da && expr_eval.get_current_this() && expr_eval.get_current_this()->has_dynamic_array(target_name)) {
                    da = expr_eval.get_current_this()->get_dynamic_array(target_name);
                }
                if (!da && !member_name.empty()) {
                    ClassObject* cl_p = nullptr;
                    if (base_var == "this" && expr_eval.get_current_this()) {
                        cl_p = expr_eval.get_current_this();
                    } else {
                        LocalVar* local = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            local = expr_eval.get_context().lookup_local(base_var);
                        }
                        if (!local && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                local = it->local_frame.get_var(base_var);
                                if (local) break;
                            }
                        }
                        if (local && local->value.aval != 0) cl_p = engine.get_class_object(local->value.aval).get();
                        if (!cl_p) {
                            size_t nid = engine.get_net_id(bp.scope, base_var);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                                cl_p = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                    }
                    if (cl_p) {
                        if (!cl_p->has_dynamic_array(member_name) && cl_p->class_def) {
                            if (const auto* mv = cl_p->class_def->find_member_var(member_name)) {
                                if (mv->is_dynamic_array) {
                                    cl_p->dynamic_arrays[member_name] = DynamicArrayObject(member_name, mv->width, mv->is_signed);
                                }
                            }
                        }
                        da = cl_p->get_dynamic_array(member_name);
                    }
                }
                if (!da) {
                    da = engine.get_dynamic_array(target_name, bp.scope);
                }
                if (da) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            int64_t idx = (int64_t)idx_val.aval;
                            da->set_elem(idx, rhs_val);
                        }
                        return;
                    } else if (auto new_arr = dynamic_cast<NewArrayNode*>(assign->rhs.get())) {
                        LogicVal sz_val = eval_expr(new_arr->size_expr.get(), bp.scope);
                        int64_t sz = sz_val.is_unknown() ? 0 : (int64_t)sz_val.aval;
                        if (sz < 0) sz = 0;
                        if (new_arr->copy_source_expr) {
                            DynamicArrayObject* src_da = nullptr;
                            if (auto src_id = dynamic_cast<IdentifierNode*>(new_arr->copy_source_expr.get())) {
                                if (expr_eval.get_context().has_active_frame()) {
                                    LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                                    if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                                }
                                if (!src_da && !bp.call_stack.empty()) {
                                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                        LocalVar* loc = it->local_frame.get_var(src_id->name);
                                        if (loc && loc->is_dynamic_array) {
                                            src_da = &loc->dyn_array_data;
                                            break;
                                        }
                                    }
                                }
                                if (!src_da) {
                                    src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                                }
                            }
                            if (src_da) {
                                da->resize_and_copy((size_t)sz, *src_da);
                            } else if (auto uc = dynamic_cast<UnpackedConcatNode*>(new_arr->copy_source_expr.get())) {
                                da->allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < uc->elements.size(); ++i) {
                                    da->set_elem(i, eval_expr(uc->elements[i].get(), bp.scope));
                                }
                            } else if (auto cat = dynamic_cast<ConcatNode*>(new_arr->copy_source_expr.get())) {
                                da->allocate((size_t)sz);
                                for (size_t i = 0; i < (size_t)sz && i < cat->elements.size(); ++i) {
                                    da->set_elem(i, eval_expr(cat->elements[i].get(), bp.scope));
                                }
                            } else {
                                da->allocate((size_t)sz);
                                LogicVal init_val = eval_expr(new_arr->copy_source_expr.get(), bp.scope);
                                for (size_t i = 0; i < (size_t)sz; ++i) {
                                    da->set_elem(i, init_val);
                                }
                            }
                        } else {
                            da->allocate((size_t)sz);
                        }
                        return;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                        }
                        if (!src_da && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_dynamic_array) {
                                    src_da = &loc->dyn_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_da) {
                            src_da = engine.get_dynamic_array(src_id->name, bp.scope);
                        }
                        if (src_da) {
                            da->resize_and_copy(src_da->size(), *src_da);
                            return;
                        }
                    } else if (auto src_ma = dynamic_cast<MemberAccessNode*>(assign->rhs.get())) {
                        DynamicArrayObject* src_da = nullptr;
                        ClassObject* src_cl = nullptr;
                        if (src_ma->var_name == "this" && expr_eval.get_current_this()) {
                            src_cl = expr_eval.get_current_this();
                        }
                        if (!src_cl && expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_ma->var_name);
                            if (loc && loc->is_class_handle && loc->value.aval != 0) src_cl = engine.get_class_object(loc->value.aval).get();
                        }
                        if (!src_cl && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_ma->var_name);
                                if (loc && loc->is_class_handle && loc->value.aval != 0) {
                                    src_cl = engine.get_class_object(loc->value.aval).get();
                                    break;
                                }
                            }
                        }
                        if (!src_cl) {
                            size_t nid = engine.get_net_id(bp.scope, src_ma->var_name);
                            if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                                src_cl = engine.get_class_object(engine.netlist[nid].value.aval).get();
                            }
                        }
                        if (src_cl && src_cl->has_dynamic_array(src_ma->member_name)) {
                            src_da = src_cl->get_dynamic_array(src_ma->member_name);
                        }
                        if (src_da) {
                            da->share_from(*src_da);
                            return;
                        }
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        if (!elems.empty() || dynamic_cast<MethodCallNode*>(assign->rhs.get()) || dynamic_cast<FunctionCallNode*>(assign->rhs.get()) || dynamic_cast<IndexSelectNode*>(assign->rhs.get()) || dynamic_cast<IdentifierNode*>(assign->rhs.get()) || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            uint32_t ew = da->elem_width;
                            bool is_s = da->is_signed;
                            for (auto& el : elems) {
                                if (!el.is_string) {
                                    el = LogicOps::cast_width(el, ew, is_s);
                                }
                            }
                            da->elements = std::move(elems);
                            return;
                        }
                    }
                }
                AssociativeArrayObject* assoc = nullptr;
                if (expr_eval.get_context().has_active_frame()) {
                    LocalVar* local = expr_eval.get_context().lookup_local(target_name);
                    if (local && local->is_associative_array) assoc = &local->assoc_array_data;
                }
                if (!assoc && !bp.call_stack.empty()) {
                    for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(target_name);
                        if (local && local->is_associative_array) {
                            assoc = &local->assoc_array_data;
                            break;
                        }
                    }
                }
                if (!assoc) {
                    assoc = engine.get_assoc_array(target_name, bp.scope);
                }
                if (assoc) {
                    if (assign->bit_idx) {
                        LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                        if (!idx_val.is_unknown()) {
                            if (assoc->is_string_key) {
                                assoc->set(idx_val.to_ascii_string(), rhs_val);
                            } else {
                                uint64_t key = idx_val.aval;
                                if (assoc->key_width < 64 && assoc->key_width > 0) {
                                    key &= ((1ULL << assoc->key_width) - 1);
                                }
                                assoc->set(key, rhs_val);
                            }
                        }
                        return;
                    } else if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
                        for (const auto& elem : ucat->elements) {
                            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                                if (pm->member_name == "default") {
                                    assoc->has_default_val = true;
                                    assoc->default_val = eval_expr(pm->value.get(), bp.scope);
                                }
                            }
                        }
                        return;
                    } else if (auto src_id = dynamic_cast<IdentifierNode*>(assign->rhs.get())) {
                        AssociativeArrayObject* src_assoc = nullptr;
                        if (expr_eval.get_context().has_active_frame()) {
                            LocalVar* loc = expr_eval.get_context().lookup_local(src_id->name);
                            if (loc && loc->is_associative_array) src_assoc = &loc->assoc_array_data;
                        }
                        if (!src_assoc && !bp.call_stack.empty()) {
                            for (auto it = bp.call_stack.rbegin(); it != bp.call_stack.rend(); ++it) {
                                LocalVar* loc = it->local_frame.get_var(src_id->name);
                                if (loc && loc->is_associative_array) {
                                    src_assoc = &loc->assoc_array_data;
                                    break;
                                }
                            }
                        }
                        if (!src_assoc) src_assoc = engine.get_assoc_array(src_id->name, bp.scope);
                        if (src_assoc) {
                            assoc->elements = src_assoc->elements;
                            assoc->str_elements = src_assoc->str_elements;
                            return;
                        }
                    }
                }
                std::string scoped_mem = scoped_full;
                if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
                    engine.net_map.find(scoped_full) == engine.net_map.end()) {
                    std::string cur_s = bp.scope;
                    while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + target_name) == engine.memory_map.end()) {
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (!cur_s.empty()) scoped_mem = cur_s + "." + target_name;
                    else if (engine.memory_map.find(target_name) != engine.memory_map.end()) {
                        scoped_mem = target_name;
                    }
                }
                if (engine.memory_map.find(scoped_mem) != engine.memory_map.end()) {
                    auto& mem = engine.memory_map.at(scoped_mem);
                    std::vector<ExpressionNode*> mem_indices;
                    if (assign->bit_idx) mem_indices.push_back(assign->bit_idx.get());
                    if (assign->bit_idx2) mem_indices.push_back(assign->bit_idx2.get());
                    for (const auto& ei : assign->extra_indices) if (ei) mem_indices.push_back(ei.get());

                    size_t U = (mem.unpacked_dims_count > 0) ? mem.unpacked_dims_count : 1;
                    size_t num_u = std::min(U, mem_indices.size());
                    uint32_t linear_addr = 0;
                    bool addr_unknown = false;
                    std::vector<uint32_t> u_strides(U, 1);
                    if (U <= 1) {
                        if (!mem_indices.empty()) {
                            LogicVal iv = eval_expr(mem_indices[0], bp.scope);
                            if (iv.is_unknown()) addr_unknown = true;
                            else linear_addr = (uint32_t)mem.to_word_offset((int64_t)iv.aval);
                        }
                    } else {
                        for (int k = (int)U - 2; k >= 0; --k) {
                            u_strides[k] = u_strides[k + 1] * (uint32_t)mem.dimensions[k + 1].size();
                        }
                        for (size_t d = 0; d < num_u; ++d) {
                            LogicVal iv = eval_expr(mem_indices[d], bp.scope);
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

                    if (!mem_indices.empty()) {
                        if (!addr_unknown) {
                            int64_t addr = (int64_t)linear_addr;
                            const PackedStructType* assign_target_st = nullptr;
        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(assign->rhs.get())) {
            if (!assign->lhs_targets.empty()) {
                std::string tname = assign->lhs_targets[0];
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
                std::string type_name = local ? local->type_name : "";
                if (type_name.empty()) {
                    size_t nid = engine.get_net_id(bp.scope, tname);
                    if (nid != (size_t)-1) {
                        type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(engine.netlist[nid].name)) type_name = engine.var_to_struct_type.at(engine.netlist[nid].name);
                            else if (engine.var_to_struct_type.count(tname)) type_name = engine.var_to_struct_type.at(tname);
                        }
                    }
                }
                if (type_name.empty()) {
                    std::string scoped_v = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                    if (engine.var_to_struct_type.count(scoped_v)) type_name = engine.var_to_struct_type.at(scoped_v);
                }
                if (!type_name.empty()) {
                    assign_target_st = expr_eval.find_struct_type(type_name, bp.scope);
                }
            }
        }
        LogicVal rhs_val = (assign_target_st && dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()))
            ? expr_eval.eval_struct_pattern(dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()), *assign_target_st, bp.scope)
            : eval_expr(assign->rhs.get(), bp.scope);
                            if (mem_indices.size() > U) {
                                LogicVal word_val = mem.get_raw_word(linear_addr);
                                ExpressionNode* bit_sel_expr = mem_indices[U];
                                LogicVal msb_val = eval_expr(bit_sel_expr, bp.scope);
                                if (!msb_val.is_unknown()) {
                                    uint32_t msb = 0, lsb = 0, slice_w = 0;
                                    ExpressionNode* lsb_node = (U == 1) ? assign->bit_lsb2.get() : nullptr;
                                    bool plus_c = (U == 1) ? assign->is_plus_colon2 : false;
                                    bool minus_c = (U == 1) ? assign->is_minus_colon2 : false;
                                    if (lsb_node) {
                                        LogicVal lsb_val = eval_expr(lsb_node, bp.scope);
                                        if (plus_c) {
                                            lsb = msb_val.aval;
                                            slice_w = lsb_val.aval;
                                            msb = lsb + slice_w - 1;
                                        } else if (minus_c) {
                                            slice_w = lsb_val.aval;
                                            msb = msb_val.aval;
                                            lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                        } else {
                                            msb = msb_val.aval;
                                            lsb = lsb_val.aval;
                                            if (msb < lsb) std::swap(msb, lsb);
                                            slice_w = msb - lsb + 1;
                                        }
                                    } else {
                                        lsb = msb_val.aval;
                                        slice_w = 1;
                                        msb = lsb;
                                    }
                                    if (lsb >= (uint32_t)mem.packed_lsb) {
                                        lsb -= (uint32_t)mem.packed_lsb;
                                    }
                                    word_val.deposit_slice(lsb, slice_w, rhs_val);
                                    mem.set_raw_word(linear_addr, word_val);
                                }
                            } else if (assign->bit_lsb && U <= 1) {
                                std::vector<int64_t> lhs_indices;
                                if (assign->is_plus_colon) {
                                    int64_t base = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t width = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : 1;
                                    for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base + i);
                                } else if (assign->is_minus_colon) {
                                    int64_t base = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t width = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : 1;
                                    for (int64_t i = 0; i < width; ++i) lhs_indices.push_back(base - i);
                                } else {
                                    int64_t msb = (int64_t)eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                    int64_t lsb = assign->bit_lsb ? (int64_t)eval_expr(assign->bit_lsb.get(), bp.scope).aval : msb;
                                    if (msb >= lsb) {
                                        for (int64_t i = msb; i >= lsb; --i) lhs_indices.push_back(i);
                                    } else {
                                        for (int64_t i = msb; i <= lsb; ++i) lhs_indices.push_back(i);
                                    }
                                }
                                std::vector<LogicVal> src_elems;
                                if (rhs_val.is_unpacked) {
                                    src_elems = rhs_val.unpacked_elements;
                                } else {
                                    src_elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                                }
                                for (size_t k = 0; k < lhs_indices.size() && k < src_elems.size(); ++k) {
                                    int64_t lhs_idx = lhs_indices[k];
                                    size_t target_word = mem.to_word_offset(lhs_idx);
                                    mem.set_raw_word(target_word, src_elems[k]);
                                }
                            } else if (num_u < U && mem_indices.size() == num_u) {
                                std::vector<LogicVal> src_elems;
                                if (rhs_val.is_unpacked) {
                                    src_elems = rhs_val.unpacked_elements;
                                } else {
                                    src_elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                                }
                                uint32_t subarray_len = (num_u > 0) ? u_strides[num_u - 1] : (uint32_t)mem.words.size();
                                for (size_t k = 0; k < subarray_len && k < src_elems.size(); ++k) {
                                    mem.set_raw_word(linear_addr + k, src_elems[k]);
                                }
                            } else {
                                LogicVal new_val = rhs_val;
                                if (assign->op != "=") {
                                    LogicVal cur_w = mem.get_raw_word(linear_addr);
                                    std::string bop = assign->op;
                                    if (!bop.empty() && bop.back() == '=') bop.pop_back();
                                    new_val = expr_eval.eval_binary_op(bop, cur_w, rhs_val);
                                }
                                LogicVal cur_w = mem.get_raw_word(linear_addr);
                                if (cur_w != new_val) {
                                    mem.set_raw_word(linear_addr, new_val);
                                    engine.scheduler.notify_mem_changed(scoped_mem);
                                }
                            }
                        }
                        return;
                    } else {
                        std::vector<LogicVal> elems;
                        if (rhs_val.is_unpacked) {
                            elems = rhs_val.unpacked_elements;
                        } else {
                            elems = expr_eval.eval_array_expr(assign->rhs.get(), bp.scope);
                        }
                        bool mem_changed = false;
                        if (!elems.empty() || dynamic_cast<UnpackedConcatNode*>(assign->rhs.get()) || dynamic_cast<ConcatNode*>(assign->rhs.get()) || dynamic_cast<ReplicateNode*>(assign->rhs.get())) {
                            if (elems.size() != mem.depth) {
                                throw std::runtime_error("[CAS-DTINPCIL] Concatenation element count (got " +
                                    std::to_string(elems.size()) + ") does not match target array size (" +
                                    std::to_string(mem.depth) + ") per IEEE 1800-2023 section 10.10");
                            }
                            for (size_t i = 0; i < mem.depth; ++i) {
                                LogicVal new_w = LogicOps::cast_width(elems[i], mem.word_width, false);
                                if (mem.get_raw_word(i) != new_w) {
                                    mem.set_raw_word(i, new_w);
                                    mem_changed = true;
                                }
                            }
                        } else {
                            uint32_t ew = mem.word_width;
                            for (size_t i = 0; i < mem.depth; ++i) {
                                uint32_t shift = (uint32_t)((mem.depth - 1 - i) * ew);
                                uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);
                                uint64_t a = (rhs_val.aval >> shift) & mask;
                                uint64_t b = (rhs_val.bval >> shift) & mask;
                                LogicVal new_w(ew, a, b);
                                if (mem.get_raw_word(i) != new_w) {
                                    mem.set_raw_word(i, new_w);
                                    mem_changed = true;
                                }
                            }
                        }
                        if (mem_changed) {
                            engine.scheduler.notify_mem_changed(scoped_mem);
                        }
                    }
                    return;
                }
                size_t net_id = (size_t)-1;
                for (const auto& kv : bp.active_explicit_imports) {
                    if (kv.first == target_name) {
                        std::string qname = kv.second.first + "::" + kv.second.second;
                        if (engine.net_map.count(qname)) {
                            net_id = engine.net_map.at(qname);
                            break;
                        }
                    }
                }
                if (net_id == (size_t)-1) {
                    for (const auto& pkg : bp.active_wildcard_imports) {
                        std::string qname = pkg + "::" + target_name;
                        if (engine.net_map.count(qname)) {
                            net_id = engine.net_map.at(qname);
                            break;
                        }
                    }
                }
                if (net_id == (size_t)-1) {
                    net_id = engine.get_net_id(bp.scope, target_name);
                }
                if (net_id == (size_t)-1) {
                    for (const auto& kv : bp.module_explicit_imports) {
                        if (kv.first == target_name) {
                            std::string qname = kv.second.first + "::" + kv.second.second;
                            if (engine.net_map.count(qname)) {
                                net_id = engine.net_map.at(qname);
                                break;
                            }
                        }
                    }
                }
                if (net_id == (size_t)-1) {
                    for (const auto& pkg : bp.module_wildcard_imports) {
                        std::string qname = pkg + "::" + target_name;
                        if (engine.net_map.count(qname)) {
                            net_id = engine.net_map.at(qname);
                            break;
                        }
                    }
                }
                bool is_member = false;
                if (net_id == (size_t)-1 && !member_name.empty()) {
                    net_id = engine.get_net_id(bp.scope, base_var);
                    if (net_id != (size_t)-1) {
                        is_member = true;
                    } else {
                        std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                        if (engine.net_map.find(scoped_base) != engine.net_map.end()) {
                            net_id = engine.net_map.at(scoped_base);
                            is_member = true;
                        } else if (engine.net_map.find(base_var) != engine.net_map.end()) {
                            net_id = engine.net_map.at(base_var);
                            is_member = true;
                        } else if (!bp.scope.empty() && engine.net_map.find(bp.scope + "::" + base_var) != engine.net_map.end()) {
                            net_id = engine.net_map.at(bp.scope + "::" + base_var);
                            is_member = true;
                        } else {
                            for (const auto& pkg : bp.active_wildcard_imports) {
                                std::string qname = pkg + "::" + base_var;
                                if (engine.net_map.count(qname)) {
                                    net_id = engine.net_map.at(qname);
                                    is_member = true;
                                    break;
                                }
                            }
                            if (net_id == (size_t)-1) {
                                for (const auto& kv : bp.active_explicit_imports) {
                                    if (kv.first == base_var) {
                                        std::string qname = kv.second.first + "::" + kv.second.second;
                                        if (engine.net_map.count(qname)) {
                                            net_id = engine.net_map.at(qname);
                                            is_member = true;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                if (net_id == (size_t)-1) {
                    if (!bp.scope.empty() && engine.net_map.find(bp.scope + "::" + target_name) != engine.net_map.end()) {
                        net_id = engine.net_map.at(bp.scope + "::" + target_name);
                    } else if (expr_eval.get_current_this()) {
                        ClassObject* cur_this = expr_eval.get_current_this();
                        if (cur_this->class_def && cur_this->class_def->has_static_member(target_name)) {
                            engine.set_class_static_var(cur_this->class_type_name, target_name, rhs_val);
                            return;
                        }
                        if (cur_this->has_property(target_name)) {
                            std::string prop_key = target_name;
                            if (assign->bit_idx) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx.get(), bp.scope).aval) + "]";
                            }
                            if (assign->bit_idx2) {
                                prop_key += "[" + std::to_string(eval_expr(assign->bit_idx2.get(), bp.scope).aval) + "]";
                            }
                            for (const auto& ei : assign->extra_indices) {
                                if (ei) prop_key += "[" + std::to_string(eval_expr(ei.get(), bp.scope).aval) + "]";
                            }
                            cur_this->set_property(prop_key, rhs_val);
                            return;
                        }
                    }
                }

                if (net_id != (size_t)-1) {
                    if (engine.netlist[net_id].has_procedural_assign) return;
                    if (is_member) {
                        std::string type_name = engine.netlist[net_id].type_name;
                        if (type_name.empty()) {
                            std::string scoped_base = bp.scope.empty() ? base_var : (bp.scope + "." + base_var);
                            if (engine.var_to_struct_type.find(scoped_base) != engine.var_to_struct_type.end()) {
                                type_name = engine.var_to_struct_type.at(scoped_base);
                            } else if (engine.var_to_struct_type.find(base_var) != engine.var_to_struct_type.end()) {
                                type_name = engine.var_to_struct_type.at(base_var);
                            } else if (engine.var_to_struct_type.find(engine.netlist[net_id].name) != engine.var_to_struct_type.end()) {
                                type_name = engine.var_to_struct_type.at(engine.netlist[net_id].name);
                            } else if (!bp.scope.empty() && engine.var_to_struct_type.find(bp.scope + "::" + base_var) != engine.var_to_struct_type.end()) {
                                type_name = engine.var_to_struct_type.at(bp.scope + "::" + base_var);
                            } else {
                                for (const auto& pkg : bp.active_wildcard_imports) {
                                    std::string qname = pkg + "::" + base_var;
                                    if (engine.var_to_struct_type.count(qname)) {
                                        type_name = engine.var_to_struct_type.at(qname);
                                        break;
                                    }
                                }
                            }
                        }
                        const PackedStructType* cur_st = expr_eval.find_struct_type_by_member(type_name, member_name, engine.netlist[net_id].width, bp.scope);
                        if (!cur_st && !type_name.empty()) {
                            std::string scoped_type = bp.scope.empty() ? type_name : (bp.scope + "." + type_name);
                            if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) cur_st = &engine.struct_types.at(scoped_type);
                            else if (engine.struct_types.find(type_name) != engine.struct_types.end()) cur_st = &engine.struct_types.at(type_name);
                            else if (!bp.scope.empty() && engine.struct_types.find(bp.scope + "::" + type_name) != engine.struct_types.end()) cur_st = &engine.struct_types.at(bp.scope + "::" + type_name);
                            else {
                                for (const auto& pkg : bp.active_wildcard_imports) {
                                    if (engine.struct_types.count(pkg + "::" + type_name)) {
                                        cur_st = &engine.struct_types.at(pkg + "::" + type_name);
                                        break;
                                    }
                                }
                            }
                        }
                        if (cur_st) {
                            std::string remaining = member_name;
                            uint32_t accum_off = 0;
                            uint32_t cur_len = engine.netlist[net_id].width;
                            bool resolved = false;
                            const StructMember* last_sm = nullptr;
                            while (!remaining.empty() && cur_st) {
                                std::string part = remaining;
                                std::string next_part = "";
                                auto d_pos = remaining.find('.');
                                if (d_pos != std::string::npos) {
                                    part = remaining.substr(0, d_pos);
                                    next_part = remaining.substr(d_pos + 1);
                                }
                                const StructMember* sm = cur_st->get_member(part);
                                if (!sm) break;
                                last_sm = sm;
                                accum_off += sm->offset;
                                cur_len = sm->width;
                                if (next_part.empty()) {
                                    resolved = true;
                                    break;
                                }
                                cur_st = nullptr;
                                std::string next_tn = sm->type_name;
                                std::string scoped_ntn = bp.scope.empty() ? next_tn : (bp.scope + "." + next_tn);
                                if (engine.struct_types.find(scoped_ntn) != engine.struct_types.end()) cur_st = &engine.struct_types.at(scoped_ntn);
                                else if (engine.struct_types.find(next_tn) != engine.struct_types.end()) cur_st = &engine.struct_types.at(next_tn);
                                remaining = next_part;
                            }
                            if (resolved) {
                                uint32_t final_off = accum_off;
                                uint32_t final_w = cur_len;
                                if (assign->bit_idx) {
                                    uint32_t ew = (last_sm && last_sm->elem_width > 0) ? last_sm->elem_width : 1;
                                    int64_t olow = last_sm ? last_sm->outer_low : 0;
                                    if (assign->bit_lsb) {
                                        uint64_t msb = eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                        uint64_t lsb = eval_expr(assign->bit_lsb.get(), bp.scope).aval;
                                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                        uint32_t count = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                        if (eff_lsb >= (uint32_t)olow) eff_lsb -= (uint32_t)olow;
                                        final_off += eff_lsb * ew;
                                        final_w = count * ew;
                                    } else {
                                        uint64_t b_idx = eval_expr(assign->bit_idx.get(), bp.scope).aval;
                                        if (b_idx >= (uint64_t)olow) b_idx -= (uint64_t)olow;
                                        final_off += (uint32_t)b_idx * ew;
                                        final_w = ew;
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto cur = old_v;
                                cur.deposit_slice(final_off, final_w, rhs_val);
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
                                return;
                            }
                        }
                        return;
                    }
                    if (assign->bit_idx) {
                        uint32_t d1_width = 1;
                        std::string full_target_name = engine.netlist[net_id].name;
                        auto it_vdm = engine.var_dimensions.find(full_target_name);
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(bp.scope.empty() ? target_name : (bp.scope + "." + target_name));
                        if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(target_name);
                        int64_t base_low = 0;
                        if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                            base_low = it_vdm->second.dimensions[0].low();
                            if (it_vdm->second.dimensions.size() > 1) {
                                uint32_t stride0 = 1;
                                for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                                    stride0 *= (uint32_t)it_vdm->second.dimensions[k].size();
                                }
                                d1_width = stride0;
                            } else {
                                const PackedStructType* st = nullptr;
                                std::string tname = engine.netlist[net_id].type_name;
                                if (tname.empty()) {
                                    if (engine.var_to_struct_type.count(full_target_name)) {
                                        tname = engine.var_to_struct_type.at(full_target_name);
                                    } else if (!bp.scope.empty() && engine.var_to_struct_type.count(bp.scope + "." + target_name)) {
                                        tname = engine.var_to_struct_type.at(bp.scope + "." + target_name);
                                    }
                                }
                                if (!tname.empty()) {
                                    std::string scoped_t = bp.scope.empty() ? tname : (bp.scope + "." + tname);
                                    if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                                    else if (!engine.simple_types.count(scoped_t) && !engine.enum_types.count(scoped_t) && engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                                }
                                if (st && st->total_width > 0) {
                                    d1_width = st->total_width;
                                } else {
                                    uint32_t total_w = engine.netlist[net_id].width;
                                    uint32_t d0_sz = (uint32_t)it_vdm->second.dimensions[0].size();
                                    if (d0_sz > 0 && total_w > d0_sz && (total_w % d0_sz == 0)) {
                                        d1_width = total_w / d0_sz;
                                    }
                                }
                            }
                        }
                        if (it_vdm != engine.var_dimensions.end() && it_vdm->second.dimensions.size() > 1 && (assign->bit_idx2 || !assign->extra_indices.empty())) {
                            std::vector<ExpressionNode*> all_indices;
                            if (assign->bit_idx) all_indices.push_back(assign->bit_idx.get());
                            if (assign->bit_idx2) all_indices.push_back(assign->bit_idx2.get());
                            for (const auto& ei : assign->extra_indices) {
                                if (ei) all_indices.push_back(ei.get());
                            }
                            size_t M = it_vdm->second.dimensions.size();
                            size_t N = all_indices.size();
                            std::vector<uint32_t> strides(M, 1);
                            for (int k = (int)M - 2; k >= 0; --k) {
                                strides[k] = strides[k + 1] * (uint32_t)it_vdm->second.dimensions[k + 1].size();
                            }
                            uint32_t total_off = 0;
                            bool any_x = false;
                            for (size_t d = 0; d < N && d < M; ++d) {
                                LogicVal iv = eval_expr(all_indices[d], bp.scope);
                                if (iv.is_unknown()) { any_x = true; break; }
                                int64_t val = iv.is_signed ? iv.to_signed() : (int64_t)iv.aval;
                                const auto& dim = it_vdm->second.dimensions[d];
                                int64_t off_in_dim = 0;
                                if (d == 1 && assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2) {
                                            off_in_dim = (dim.left >= dim.right) ? (val - dim.right) : (dim.right - val);
                                        } else if (assign->is_minus_colon2) {
                                            uint32_t w = lsb_v2.aval;
                                            int64_t b_lsb = (val >= (int64_t)w - 1) ? (val - ((int64_t)w - 1)) : 0;
                                            off_in_dim = (dim.left >= dim.right) ? (b_lsb - dim.right) : (dim.right - val);
                                        } else {
                                            int64_t lsb_val = lsb_v2.is_signed ? lsb_v2.to_signed() : (int64_t)lsb_v2.aval;
                                            if (dim.left >= dim.right) {
                                                off_in_dim = std::min(val, lsb_val) - dim.right;
                                            } else {
                                                off_in_dim = dim.right - std::max(val, lsb_val);
                                            }
                                        }
                                    }
                                } else {
                                    off_in_dim = (dim.left >= dim.right) ? (val - dim.right) : (dim.right - val);
                                }
                                if (off_in_dim < 0) off_in_dim = 0;
                                total_off += (uint32_t)off_in_dim * strides[d];
                            }
                            if (!any_x) {
                                uint32_t slice_w = (N < M) ? strides[N - 1] : 1;
                                if (assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2 || assign->is_minus_colon2) slice_w = lsb_v2.aval;
                                        else {
                                            uint32_t b_msb = eval_expr(assign->bit_idx2.get(), bp.scope).aval;
                                            uint32_t b_lsb = lsb_v2.aval;
                                            slice_w = (b_msb >= b_lsb) ? (b_msb - b_lsb + 1) : (b_lsb - b_msb + 1);
                                        }
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto cur = old_v;
                                cur.deposit_slice(total_off, slice_w, rhs_val);
                                engine.netlist[target_id].set(cur);
                                if (target_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[target_id]) {
                                        if (other_id != target_id && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(cur);
                                        }
                                    }
                                }
                                if (engine.netlist[target_id].value != old_v) {
                                    engine.scheduler.notify_net_changed(target_id);
                                }
                                return;
                            }
                        }
                        if (assign->bit_idx2) {
                            LogicVal idx_v = eval_expr(assign->bit_idx.get(), bp.scope);
                            LogicVal idx_v2 = eval_expr(assign->bit_idx2.get(), bp.scope);
                            if (!idx_v.is_unknown() && !idx_v2.is_unknown()) {
                                uint32_t elem_idx = idx_v.aval;
                                if (base_low > 0 && elem_idx >= (uint32_t)base_low) elem_idx -= (uint32_t)base_low;
                                uint32_t lsb = 0, slice_w = 1;
                                if (assign->bit_lsb2) {
                                    LogicVal lsb_v2 = eval_expr(assign->bit_lsb2.get(), bp.scope);
                                    if (!lsb_v2.is_unknown()) {
                                        if (assign->is_plus_colon2) {
                                            uint32_t b_base = idx_v2.aval;
                                            slice_w = lsb_v2.aval;
                                            lsb = elem_idx * d1_width + b_base;
                                        } else if (assign->is_minus_colon2) {
                                            slice_w = lsb_v2.aval;
                                            uint32_t b_base = idx_v2.aval;
                                            uint32_t b_lsb = (b_base >= slice_w - 1) ? (b_base - (slice_w - 1)) : 0;
                                            lsb = elem_idx * d1_width + b_lsb;
                                        } else {
                                            uint32_t b_msb = idx_v2.aval;
                                            uint32_t b_lsb = lsb_v2.aval;
                                            if (b_msb < b_lsb) std::swap(b_msb, b_lsb);
                                            slice_w = b_msb - b_lsb + 1;
                                            lsb = elem_idx * d1_width + b_lsb;
                                        }
                                    }
                                } else {
                                    slice_w = 1;
                                    lsb = elem_idx * d1_width + idx_v2.aval;
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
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
                                return;
                            }
                        } else if (assign->bit_lsb) {
                            LogicVal msb_val = eval_expr(assign->bit_idx.get(), bp.scope);
                            LogicVal lsb_val = eval_expr(assign->bit_lsb.get(), bp.scope);
                            if (!msb_val.is_unknown() && !lsb_val.is_unknown()) {
                                uint32_t msb = 0, lsb = 0, slice_w = 0;
                                if (assign->is_plus_colon) {
                                    lsb = msb_val.aval;
                                    slice_w = lsb_val.aval;
                                    msb = lsb + slice_w - 1;
                                } else if (assign->is_minus_colon) {
                                    slice_w = lsb_val.aval;
                                    msb = msb_val.aval;
                                    lsb = (msb >= slice_w - 1) ? (msb - (slice_w - 1)) : 0;
                                } else {
                                    msb = msb_val.aval;
                                    lsb = lsb_val.aval;
                                    if (msb < lsb) std::swap(msb, lsb);
                                    if (d1_width > 1 && it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                                        const auto& dim0 = it_vdm->second.dimensions[0];
                                        int64_t off_l = (dim0.left >= dim0.right) ? ((int64_t)lsb - dim0.right) : (dim0.right - (int64_t)lsb);
                                        int64_t off_m = (dim0.left >= dim0.right) ? ((int64_t)msb - dim0.right) : (dim0.right - (int64_t)msb);
                                        if (off_l > off_m) std::swap(off_l, off_m);
                                        lsb = (uint32_t)off_l * d1_width;
                                        slice_w = (uint32_t)(off_m - off_l + 1) * d1_width;
                                    } else {
                                        slice_w = msb - lsb + 1;
                                        if (base_low > 0 && lsb >= (uint32_t)base_low) lsb -= (uint32_t)base_low;
                                    }
                                }
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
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
                                return;
                            }
                        } else {
                            LogicVal idx_val = eval_expr(assign->bit_idx.get(), bp.scope);
                            if (!idx_val.is_unknown()) {
                                size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                                auto old_v = engine.netlist[target_id].value;
                                if (old_v.is_string || engine.netlist[target_id].type_name == "string") {
                                    int64_t s_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                    if (s_idx >= 0 && (size_t)s_idx < old_v.str_val.size()) {
                                    char ch = (char)(rhs_val.aval & 0xFF);
                                    if (ch != 0) {
                                        auto cur = old_v;
                                        cur.str_val[s_idx] = ch;
                                        engine.netlist[target_id].set(cur);
                                        if (target_id < engine.alias_members.size()) {
                                            for (size_t other_id : engine.alias_members[target_id]) {
                                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                                    engine.netlist[other_id].set(cur);
                                                }
                                            }
                                        }
                                        engine.scheduler.notify_net_changed(target_id);
                                    }
                                    }
                                    return;
                                }
                                int64_t signed_idx = idx_val.is_signed ? idx_val.to_signed() : (int64_t)idx_val.aval;
                                if (base_low != 0 && signed_idx >= base_low) signed_idx -= base_low;
                                uint32_t elem_idx = (uint32_t)signed_idx;
                                uint32_t lsb = 0, slice_w = 1;
                                if (d1_width > 1) {
                                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                                        const auto& dim0 = it_vdm->second.dimensions[0];
                                        int64_t off = (dim0.left >= dim0.right) ? (signed_idx - dim0.right) : (dim0.right - signed_idx);
                                        if (off < 0) off = 0;
                                        lsb = (uint32_t)off * d1_width;
                                    } else {
                                        lsb = elem_idx * d1_width;
                                    }
                                    slice_w = d1_width;
                                } else {
                                    lsb = elem_idx;
                                    slice_w = 1;
                                }
                                auto old_slice = old_v.extract_slice(lsb, slice_w);
                                LogicVal val_to_cast = rhs_val;
                                if (assign->op != "=" && !assign->op.empty()) {
                                    std::string bop = assign->op;
                                    if (bop.back() == '=') bop.pop_back();
                                    val_to_cast = expr_eval.eval_binary_op(bop, old_slice, rhs_val);
                                }
                                LogicVal casted_slice = LogicOps::cast_width(val_to_cast, slice_w, engine.netlist[target_id].is_signed);
                                if (old_slice == casted_slice) {
                                    return;
                                }
                                auto cur = old_v;
                                cur.deposit_slice(lsb, slice_w, casted_slice);
                                if (cur == old_v) {
                                    return;
                                }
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
                                return;
                            }
                        }
                    } else {
                        if (engine.netlist[net_id].is_class_handle && rhs_val.aval != 0) {
                            auto rhs_obj = engine.get_class_object(rhs_val.aval);
                            std::string net_type = engine.get_class_type(target_name, bp.scope);
                            if (rhs_obj && !net_type.empty() && !rhs_obj->is_instance_of(net_type)) {
                                throw std::runtime_error("[CAS-DTINPCIL] Incompatible class assignment: '" + rhs_obj->class_type_name + "' is not a subtype of '" + net_type + "' per IEEE 1800-2023 section 8.26");
                            }
                        }
                        size_t target_id = (net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[net_id] : net_id;
                        if (!engine.netlist[target_id].has_procedural_assign) {
                            LogicVal old_v = engine.netlist[target_id].value;
                            LogicVal ext_rhs = extend_unsized_literal_if_needed(assign->rhs.get(), rhs_val, engine.netlist[target_id].width);
                            LogicVal casted = (engine.netlist[target_id].type_name == "string" ||
                                               engine.netlist[target_id].type_name == "real" ||
                                               engine.netlist[target_id].type_name == "shortreal")
                                ? ext_rhs
                                : LogicOps::cast_width(ext_rhs, engine.netlist[target_id].width, engine.netlist[target_id].is_signed && ext_rhs.is_signed);
                            engine.netlist[target_id].set(casted);
                            if (target_id < engine.alias_members.size()) {
                                for (size_t other_id : engine.alias_members[target_id]) {
                                    if (other_id != target_id && other_id < engine.netlist.size()) {
                                        engine.netlist[other_id].set(casted);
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
        }
        return;
    }

    // IEEE 1800-2023 §10.4.2: Procedural Continuous Assignment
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
            return;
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
        return;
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
            return;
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
        return;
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
