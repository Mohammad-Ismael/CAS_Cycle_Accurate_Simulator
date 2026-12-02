#include "evaluator_internal.hpp"

bool Evaluator::exec_system_task_stmt(StatementNode* stmt, BoundProcess& bp) {
    if (auto sc = dynamic_cast<SysCastStatementNode*>(stmt)) {
        SysCastCallNode call(sc->dest_expr ? sc->dest_expr->clone() : nullptr,
                             sc->src_expr ? sc->src_expr->clone() : nullptr);
        LogicVal res = expr_eval.eval(&call, bp.scope);
        if (res.aval == 0) {
            throw std::runtime_error("[CAS-CAST-ERR] Runtime error: $cast failed (incompatible class types or invalid handle)");
        }
        return true;
    }

    if (auto vc = dynamic_cast<VoidCastStatementNode*>(stmt)) {
        if (vc->expr) {
            eval_expr(vc->expr.get(), bp.scope);
        }
        return true;
    }

    if (auto asrt = dynamic_cast<AssertPropertyStatementNode*>(stmt)) {
        if (asrt->is_expect) {
            return true;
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
            if (is_known_true(dis_val) || dis_val.is_unknown()) return true;
        }

        size_t rst_nid = engine.get_net_id(bp.scope, "rst_ni");
        if (rst_nid == (size_t)-1) rst_nid = engine.get_net_id(bp.scope, "rst_n");
        if (rst_nid != (size_t)-1) {
            const auto& rst_val = engine.netlist[rst_nid].value;
            if (rst_val.is_unknown() || rst_val.aval == 0) return true;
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
        return true;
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
        return true;
    }

    if (auto disp = dynamic_cast<DisplayStatementNode*>(stmt)) {
        if (disp->is_on_off_control) {
            engine.set_monitor_allowed(disp->monitor_enable);
            return true;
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
            if (!engine.is_display_allowed()) return true;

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
                return true;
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
        return true;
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
            return true;
        }
        return true;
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
        return true;
    }

    if (auto ex = dynamic_cast<ExitStatementNode*>(stmt)) {
        bp.completed = true;
        return true;
    }

    // IEEE 1800-2023 §10.6.1: Non-blocking Assignment (with optional intra-assignment delay)
    if (auto tcall = dynamic_cast<TaskCallNode*>(stmt)) {
        std::string tname = tcall->task_name;
        if (!tcall->task_name.empty() && tcall->task_name[0] == '$') {
            VpiSystfImpl* systf = VpiRuntime::find_systf(tcall->task_name);
            if (systf && systf->data.calltf) {
                systf->data.calltf(systf->data.user_data);
                return true;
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
            return true;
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
            return true;
        }

        if (tcall->task_name == "$readmemh" || tcall->task_name == "$readmemb") {
            if (tcall->args.size() < 2) return true;
            bool is_hex = (tcall->task_name == "$readmemh");
            LogicVal fn_val = eval_expr(tcall->args[0].get(), bp.scope);
            std::string filename = fn_val.is_string ? fn_val.str_val : "";
            if (filename.empty()) return true;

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

            if (!target_mem && !target_assoc) return true;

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
            if (!ifs.is_open()) return true;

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
            return true;
        }

        if (tcall->task_name == "$fwrite" || tcall->task_name == "$fdisplay") {
            if (tcall->args.empty()) return true;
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
            return true;
        }

        if (tcall->task_name == "$swrite" || tcall->task_name == "$swriteb" ||
            tcall->task_name == "$swriteo" || tcall->task_name == "$swriteh") {
            if (tcall->args.empty() || !tcall->args[0]) return true;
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
            return true;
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
            return true;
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
            return true;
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
            return true;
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
            return true;
        }

        if (tcall->task_name == "$sscanf") {
            expr_eval.eval_sscanf(tcall->args, bp.scope);
            return true;
        }

        if (tcall->task_name == "$fscanf") {
            expr_eval.eval_fscanf(tcall->args, bp.scope);
            return true;
        }

        if (tname == "srandom") {
            ClassObject* cl_obj = expr_eval.get_current_this();
            if (cl_obj) {
                uint32_t seed = 0;
                if (!tcall->args.empty()) {
                    seed = static_cast<uint32_t>(expr_eval.eval(tcall->args[0].get(), bp.scope).aval);
                }
                cl_obj->srandom(seed);
                return true;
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
            return true;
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
                return true;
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
            return true;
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
            return true;
        }
        return true;
    }
    return false;
}
