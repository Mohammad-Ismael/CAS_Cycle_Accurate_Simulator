#include "evaluator_internal.hpp"

void Evaluator::report_rt_violation(const std::string& file, int line, const char* msg) {
    std::string formatted = "\"" + file + "\", " + std::to_string(line) + ": " + msg + "\n";
    uint32_t pid = engine.scheduler.current_running_comb_proc;
    if (pid != UINT32_MAX) {
        engine.scheduler.pending_comb_rt_violations[pid].push_back(std::move(formatted));
    } else {
        std::cerr << formatted;
    }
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

