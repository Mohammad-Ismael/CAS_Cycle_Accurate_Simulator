#include "../../include/frontend/parser.hpp"
#include <stdexcept>
#include <functional>
#include <cmath>

std::unique_ptr<StatementNode> Parser::parse_control_or_system_stmt(const std::string& stmt_label, bool& handled) {
    handled = true;
    if (match(TokenType::TOKEN_CYCLE_DELAY)) {
        std::unique_ptr<ExpressionNode> cycle_expr = nullptr;
        if (current.type == TokenType::TOKEN_NUMBER) {
            uint64_t n = current.num_val;
            advance();
            cycle_expr = std::make_unique<NumberNode>(n, 32);
        } else if (match(TokenType::TOKEN_LPAREN)) {
            cycle_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cycle delay expression");
        } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
            std::string id_name = current.text;
            advance();
            cycle_expr = std::make_unique<IdentifierNode>(id_name);
        } else {
            cycle_expr = parse_expression();
        }

        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after cycle delay statement");
        return std::make_unique<CycleDelayStatementNode>(std::move(cycle_expr));
    }

    // 2. Delay Statement (#5; or #delay_ticks; or #5 clk = ~clk;)
    if (match(TokenType::TOKEN_HASH)) {
        std::unique_ptr<ExpressionNode> delay_expr = nullptr;
        uint64_t d = 0;
        bool is_time_lit = false;
        double lit_time_fs = 0.0;
        double raw_d = -1.0;
        if (current.type == TokenType::TOKEN_NUMBER) {
            if (current.is_time_literal && (current.time_fs > 0 || current.time_fs_real > 0.0)) {
                is_time_lit = true;
                lit_time_fs = (current.time_fs_real > 0.0) ? current.time_fs_real : (double)current.time_fs;
                d = (uint64_t)std::round(lit_time_fs / 1000000.0);
                if (d == 0 && lit_time_fs > 0.0) d = 1;
            } else if (current.is_real) {
                raw_d = current.real_val;
                d = static_cast<uint64_t>(std::round(current.real_val * Lexer::get_timescale_ratio()));
            } else {
                raw_d = (double)current.num_val;
                d = current.num_val * Lexer::get_timescale_ratio();
            }
            advance();
        } else if (match(TokenType::TOKEN_LPAREN)) {
            delay_expr = parse_expression();
            if (match(TokenType::TOKEN_COLON)) {
                auto typ_e = parse_expression();
                delay_expr = std::move(typ_e);
                if (match(TokenType::TOKEN_COLON)) {
                    parse_expression();
                }
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing delay expression");
        } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
            std::string id_name = current.text;
            advance();
            delay_expr = std::make_unique<IdentifierNode>(id_name);
        } else {
            delay_expr = parse_expression();
        }

        auto make_delay_node = [&]() {
            auto dnode = std::make_unique<DelayStatementNode>(d, std::move(delay_expr));
            dnode->is_time_literal = is_time_lit;
            dnode->time_fs = lit_time_fs;
            dnode->raw_delay = raw_d;
            return dnode;
        };

        if (match(TokenType::TOKEN_SEMICOLON)) {
            return make_delay_node();
        }

        auto target_stmt = parse_statement();
        std::vector<std::unique_ptr<StatementNode>> stmts;
        stmts.push_back(make_delay_node());
        stmts.push_back(std::move(target_stmt));
        return std::make_unique<BlockStatementNode>(std::move(stmts));
    }

    // 3. Procedural Event Control: @(posedge clk), @(negedge clk), @(signal), @event, @(a or b)
    if (match(TokenType::TOKEN_AT)) {
        std::vector<std::pair<EdgeType, std::string>> events;
        std::vector<std::unique_ptr<ExpressionNode>> first_indices;
        if (match(TokenType::TOKEN_LPAREN)) {
            while (true) {
                EdgeType edge = EdgeType::LEVEL;
                bool is_edge_kw = false;
                if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
                else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;
                else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "edge") {
                    advance();
                    is_edge_kw = true;
                }

                std::string sig = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in event control");
                std::vector<std::unique_ptr<ExpressionNode>> cur_indices;
                while (true) {
                    if (match(TokenType::TOKEN_DOT)) {
                        sig += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in event control");
                    } else if (match(TokenType::TOKEN_COLON_COLON)) {
                        sig += "::" + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in event control");
                    } else if (match(TokenType::TOKEN_LBRACKET)) {
                        cur_indices.push_back(parse_expression());
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in event control index");
                    } else {
                        break;
                    }
                }
                if (first_indices.empty() && !cur_indices.empty()) {
                    first_indices = std::move(cur_indices);
                }
                if (match(TokenType::TOKEN_IFF)) {
                    parse_expression();
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff") {
                    advance();
                    parse_expression();
                }
                if (is_edge_kw) {
                    events.push_back({EdgeType::POSEDGE, sig});
                    events.push_back({EdgeType::NEGEDGE, sig});
                } else {
                    events.push_back({edge, sig});
                }
                if (match(TokenType::TOKEN_OR) || match(TokenType::TOKEN_GATE_OR) || match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing event control");
        } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
            std::string sig = current.text;
            advance();
            while (true) {
                if (match(TokenType::TOKEN_DOT)) {
                    sig += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in event control");
                } else if (match(TokenType::TOKEN_COLON_COLON)) {
                    sig += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in event control");
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    first_indices.push_back(parse_expression());
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in event control index");
                } else {
                    break;
                }
            }
            events.push_back({EdgeType::LEVEL, sig});
        } else {
            throw std::runtime_error("Expected identifier or '(' after '@'");
        }

        EdgeType primary_edge = events.empty() ? EdgeType::LEVEL : events[0].first;
        std::string primary_sig = events.empty() ? "" : events[0].second;
        auto ev_node = std::make_unique<EventControlStatementNode>(primary_edge, primary_sig);
        ev_node->index_exprs = std::move(first_indices);
        ev_node->events = std::move(events);

        if (match(TokenType::TOKEN_SEMICOLON)) {
            return ev_node;
        }

        auto target_stmt = parse_statement();
        std::vector<std::unique_ptr<StatementNode>> stmts;
        stmts.push_back(std::move(ev_node));
        stmts.push_back(std::move(target_stmt));
        return std::make_unique<BlockStatementNode>(std::move(stmts));
    }

    // 4. Forever Loop
    if (match(TokenType::TOKEN_FOREVER)) {
        auto body = parse_statement_or_block();
        return std::make_unique<ForeverStatementNode>(std::move(body));
    }

    // Fork-Join Parallel Block (IEEE 1800-2023 §9.3.2)
    if (match(TokenType::TOKEN_FORK)) {
        std::string fork_label = "";
        if (match(TokenType::TOKEN_COLON)) {
            fork_label = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected fork block label");
        }

        in_fork_depth++;
        std::vector<std::unique_ptr<StatementNode>> branches;
        while (current.type != TokenType::TOKEN_JOIN &&
               current.type != TokenType::TOKEN_JOIN_ANY &&
               current.type != TokenType::TOKEN_JOIN_NONE &&
               current.type != TokenType::TOKEN_EOF) {
            branches.push_back(parse_statement());
        }
        in_fork_depth--;

        JoinType jt = JoinType::JOIN;
        if (match(TokenType::TOKEN_JOIN)) {
            jt = JoinType::JOIN;
        } else if (match(TokenType::TOKEN_JOIN_ANY)) {
            jt = JoinType::JOIN_ANY;
        } else if (match(TokenType::TOKEN_JOIN_NONE)) {
            jt = JoinType::JOIN_NONE;
        } else {
            throw std::runtime_error("Expected 'join', 'join_any', or 'join_none'");
        }

        if (current_parsing_function != nullptr && jt != JoinType::JOIN_NONE) {
            throw std::runtime_error("Functions cannot contain fork-join or fork-join_any blocks per IEEE 1800-2023 13.4.4");
        }

        if (match(TokenType::TOKEN_COLON)) {
            std::string join_label = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected join block label");
            if (!fork_label.empty() && join_label != fork_label) {
                throw std::runtime_error("Fork end label '" + join_label + "' does not match fork label '" + fork_label + "'");
            }
        }
        match(TokenType::TOKEN_SEMICOLON);

        return std::make_unique<ForkStatementNode>(jt, std::move(branches), fork_label);
    }

    // disable statement (IEEE 1800-2023 §9.6.2)
    if (match(TokenType::TOKEN_DISABLE)) {
        if (match(TokenType::TOKEN_FORK)) {
            match(TokenType::TOKEN_SEMICOLON);
            return std::make_unique<DisableForkStatementNode>();
        }
        std::string target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected block or task identifier after 'disable'");
        while (match(TokenType::TOKEN_DOT)) {
            target += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in disable target");
        }
        match(TokenType::TOKEN_SEMICOLON);
        return std::make_unique<DisableStatementNode>(target);
    }

    // wait fork (IEEE 1800-2023 §9.6.3), wait (e.triggered) (IEEE 1800-2023 §15.5), or wait (expr) [stmt] (IEEE 1800-2023 §9.4.3)
    if (match(TokenType::TOKEN_WAIT)) {
        if (match(TokenType::TOKEN_FORK)) {
            match(TokenType::TOKEN_SEMICOLON);
            return std::make_unique<WaitForkStatementNode>();
        }
        if (match(TokenType::TOKEN_LPAREN)) {
            auto cond = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing wait(...)");
            if (auto ma = dynamic_cast<MemberAccessNode*>(cond.get())) {
                if (ma->member_name == "triggered") {
                    match(TokenType::TOKEN_SEMICOLON);
                    return std::make_unique<WaitEventTriggeredStatementNode>(ma->var_name);
                }
            }
            std::unique_ptr<StatementNode> body = nullptr;
            if (!match(TokenType::TOKEN_SEMICOLON)) {
                body = parse_statement();
            }
            return std::make_unique<WaitConditionStatementNode>(std::move(cond), std::move(body));
        }
        throw std::runtime_error("Expected 'fork' or '(' after 'wait'");
    }

    // Event Trigger: -> e; or ->> e; (IEEE 1800-2023 §15.4)
    if (match(TokenType::TOKEN_TRIGGER)) {
        std::string ev_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected event identifier after '->'");
        std::vector<std::unique_ptr<ExpressionNode>> indices;
        while (true) {
            if (match(TokenType::TOKEN_DOT)) {
                ev_name += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in event trigger");
            } else if (match(TokenType::TOKEN_COLON_COLON)) {
                ev_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in event trigger");
            } else if (match(TokenType::TOKEN_LBRACKET)) {
                indices.push_back(parse_expression());
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in event trigger index");
            } else {
                break;
            }
        }
        match(TokenType::TOKEN_SEMICOLON);
        auto node = std::make_unique<EventTriggerStatementNode>(ev_name, /*is_nonblocking=*/false);
        node->index_exprs = std::move(indices);
        return node;
    }
    if (match(TokenType::TOKEN_NONBLOCKING_TRIGGER)) {
        std::string ev_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected event identifier after '->>'");
        std::vector<std::unique_ptr<ExpressionNode>> indices;
        while (true) {
            if (match(TokenType::TOKEN_DOT)) {
                ev_name += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in event trigger");
            } else if (match(TokenType::TOKEN_COLON_COLON)) {
                ev_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in event trigger");
            } else if (match(TokenType::TOKEN_LBRACKET)) {
                indices.push_back(parse_expression());
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in event trigger index");
            } else {
                break;
            }
        }
        match(TokenType::TOKEN_SEMICOLON);
        auto node = std::make_unique<EventTriggerStatementNode>(ev_name, /*is_nonblocking=*/true);
        node->index_exprs = std::move(indices);
        return node;
    }

    // Foreach Loop (§12.7.3)
    if (match(TokenType::TOKEN_FOREACH)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'foreach'");
        std::string arr_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected array identifier in foreach");
        while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
            if (match(TokenType::TOKEN_DOT)) {
                arr_name += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in foreach");
            } else if (current.type == TokenType::TOKEN_LBRACKET) {
                advance(); // consume '['
                std::vector<std::string> loop_vars;
                std::string idx_content = "";
                while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) {
                        loop_vars.push_back(current.text);
                    } else if (current.type != TokenType::TOKEN_COMMA) {
                        loop_vars.push_back("");
                    }
                    if (!idx_content.empty()) idx_content += " ";
                    idx_content += current.text;
                    advance();
                    if (match(TokenType::TOKEN_COMMA)) {
                        idx_content += ",";
                    }
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in foreach");
                if (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                    arr_name += "[" + idx_content + "]";
                } else {
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing foreach header");
                    auto body = parse_statement_or_block();
                    return std::make_unique<ForeachStatementNode>(arr_name, std::move(loop_vars), std::move(body));
                }
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing foreach header");
        auto body = parse_statement_or_block();
        return std::make_unique<ForeachStatementNode>(arr_name, std::vector<std::string>{}, std::move(body));
    }

    // 5. For Loop
    if (match(TokenType::TOKEN_FOR)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'for'");

        auto parse_for_single_assign = [&]() -> std::unique_ptr<StatementNode> {
            std::unique_ptr<StatementNode> cur_assign = nullptr;
            if (current.type == TokenType::TOKEN_PLUS_PLUS || current.type == TokenType::TOKEN_MINUS_MINUS) {
                std::string inc_op = current.text;
                advance();
                std::string target = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected loop variable in for step/init");
                auto lhs_id = std::make_unique<IdentifierNode>(target);
                auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
                auto op_expr = (inc_op == "++")
                    ? std::make_unique<BinaryOpNode>("+", std::move(lhs_id), std::move(one))
                    : std::make_unique<BinaryOpNode>("-", std::move(lhs_id), std::move(one));
                cur_assign = std::make_unique<BlockingAssignNode>(target, std::move(op_expr));
            } else if (match(TokenType::TOKEN_LBRACE)) {
                std::vector<std::string> targets;
                std::vector<std::unique_ptr<ExpressionNode>> target_exprs;
                while (true) {
                    std::string t = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in concatenation target list");
                    while (match(TokenType::TOKEN_DOT)) {
                        t += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in concatenation target");
                    }
                    std::unique_ptr<ExpressionNode> target_expr = nullptr;
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        auto idx_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                            inode->is_plus_colon = true;
                            target_expr = std::move(inode);
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                            inode->is_minus_colon = true;
                            target_expr = std::move(inode);
                        } else if (match(TokenType::TOKEN_COLON)) {
                            auto lsb_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(lsb_expr));
                            inode->is_part_select = true;
                            target_expr = std::move(inode);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            target_expr = std::make_unique<IndexSelectNode>(t, std::move(idx_expr));
                        }
                    } else {
                        target_expr = std::make_unique<IdentifierNode>(t);
                    }
                    targets.push_back(t);
                    target_exprs.push_back(std::move(target_expr));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing concatenation target list");
                std::string op_str = "";
                if (match(TokenType::TOKEN_PLUS_EQUAL)) op_str = "+";
                else if (match(TokenType::TOKEN_MINUS_EQUAL)) op_str = "-";
                else if (match(TokenType::TOKEN_STAR_EQUAL)) op_str = "*";
                else if (match(TokenType::TOKEN_SLASH_EQUAL)) op_str = "/";
                else if (match(TokenType::TOKEN_PERCENT_EQUAL)) op_str = "%";
                else if (match(TokenType::TOKEN_AND_EQUAL)) op_str = "&";
                else if (match(TokenType::TOKEN_OR_EQUAL)) op_str = "|";
                else if (match(TokenType::TOKEN_XOR_EQUAL)) op_str = "^";
                else if (match(TokenType::TOKEN_SHL_EQUAL)) op_str = "<<";
                else if (match(TokenType::TOKEN_SHR_EQUAL)) op_str = ">>";
                else if (match(TokenType::TOKEN_ASHR_EQUAL)) op_str = ">>>";
                else if (match(TokenType::TOKEN_ASHL_EQUAL)) op_str = "<<<";
                else {
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in concatenation blocking assignment");
                }
                auto rhs = parse_expression();
                if (!op_str.empty()) {
                    std::vector<std::unique_ptr<ExpressionNode>> lhs_elems;
                    for (const auto& te : target_exprs) {
                        lhs_elems.push_back(te->clone());
                    }
                    auto lhs_cat = std::make_unique<ConcatNode>(std::move(lhs_elems));
                    auto bnode = std::make_unique<BinaryOpNode>(op_str, std::move(lhs_cat), std::move(rhs));
                    bnode->is_compound_assign = true;
                    rhs = std::move(bnode);
                }
                auto node = std::make_unique<BlockingAssignNode>(targets, std::move(rhs), 0);
                node->lhs_target_exprs = std::move(target_exprs);
                cur_assign = std::move(node);
            } else {
                std::string target = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in for loop");
                while (match(TokenType::TOKEN_DOT)) {
                    target += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                }
                std::unique_ptr<ExpressionNode> target_idx = nullptr;
                if (match(TokenType::TOKEN_LBRACKET)) {
                    target_idx = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");
                }
                if (match(TokenType::TOKEN_PLUS_PLUS)) {
                    std::unique_ptr<ExpressionNode> lhs_id = target_idx ? std::unique_ptr<ExpressionNode>(std::make_unique<IndexSelectNode>(target, target_idx->clone())) : std::unique_ptr<ExpressionNode>(std::make_unique<IdentifierNode>(target));
                    auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
                    auto add = std::make_unique<BinaryOpNode>("+", std::move(lhs_id), std::move(one));
                    cur_assign = std::make_unique<BlockingAssignNode>(target, std::move(add), std::move(target_idx));
                } else if (match(TokenType::TOKEN_MINUS_MINUS)) {
                    std::unique_ptr<ExpressionNode> lhs_id = target_idx ? std::unique_ptr<ExpressionNode>(std::make_unique<IndexSelectNode>(target, target_idx->clone())) : std::unique_ptr<ExpressionNode>(std::make_unique<IdentifierNode>(target));
                    auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
                    auto sub = std::make_unique<BinaryOpNode>("-", std::move(lhs_id), std::move(one));
                    cur_assign = std::make_unique<BlockingAssignNode>(target, std::move(sub), std::move(target_idx));
                } else {
                    std::string comp_op = "";
                    if (match(TokenType::TOKEN_PLUS_EQUAL)) comp_op = "+";
                    else if (match(TokenType::TOKEN_MINUS_EQUAL)) comp_op = "-";
                    else if (match(TokenType::TOKEN_STAR_EQUAL)) comp_op = "*";
                    else if (match(TokenType::TOKEN_SLASH_EQUAL)) comp_op = "/";
                    else if (match(TokenType::TOKEN_PERCENT_EQUAL)) comp_op = "%";
                    else if (match(TokenType::TOKEN_AND_EQUAL)) comp_op = "&";
                    else if (match(TokenType::TOKEN_OR_EQUAL)) comp_op = "|";
                    else if (match(TokenType::TOKEN_XOR_EQUAL)) comp_op = "^";
                    else if (match(TokenType::TOKEN_SHL_EQUAL)) comp_op = "<<";
                    else if (match(TokenType::TOKEN_SHR_EQUAL)) comp_op = ">>";
                    else if (match(TokenType::TOKEN_ASHL_EQUAL)) comp_op = "<<<";
                    else if (match(TokenType::TOKEN_ASHR_EQUAL)) comp_op = ">>>";
                    else {
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in for assignment");
                    }
                    auto rhs = parse_expression();
                    if (!comp_op.empty()) {
                        std::unique_ptr<ExpressionNode> lhs_id = target_idx ? std::unique_ptr<ExpressionNode>(std::make_unique<IndexSelectNode>(target, target_idx->clone())) : std::unique_ptr<ExpressionNode>(std::make_unique<IdentifierNode>(target));
                        auto op = std::make_unique<BinaryOpNode>(comp_op, std::move(lhs_id), std::move(rhs));
                        op->is_compound_assign = true;
                        rhs = std::move(op);
                    }
                    cur_assign = std::make_unique<BlockingAssignNode>(target, std::move(rhs), std::move(target_idx));
                }
            }
            return cur_assign;
        };

        std::unique_ptr<StatementNode> init_stmt = nullptr;
        if (current.type == TokenType::TOKEN_SEMICOLON) {
            advance();
        } else {
            bool is_var_decl = ((current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") ||
                               current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
                               current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
                               current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_SHORTREAL ||
                               current.type == TokenType::TOKEN_REAL ||
                               (current.type == TokenType::TOKEN_IDENTIFIER &&
                                (current.text == "int" || current.text == "byte" || current.text == "shortint" ||
                                 current.text == "longint" || current.text == "string" || current.text == "chandle" ||
                                 is_typedef(current.text) || is_simple_typedef(current.text))));
            if (is_var_decl) {
                init_stmt = parse_statement();
            } else {
                std::vector<std::unique_ptr<StatementNode>> init_stmts;
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                    auto cur_init = parse_for_single_assign();
                    if (cur_init) init_stmts.push_back(std::move(cur_init));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after for initialization");
                if (init_stmts.size() == 1) {
                    init_stmt = std::move(init_stmts[0]);
                } else if (!init_stmts.empty()) {
                    auto blk = std::make_unique<BlockStatementNode>();
                    blk->statements = std::move(init_stmts);
                    init_stmt = std::move(blk);
                }
            }
        }
        std::unique_ptr<ExpressionNode> cond_expr = nullptr;
        if (current.type != TokenType::TOKEN_SEMICOLON) {
            cond_expr = parse_expression();
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after for condition");
        
        std::vector<std::unique_ptr<StatementNode>> step_stmts;
        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
            auto cur_step = parse_for_single_assign();
            if (cur_step) step_stmts.push_back(std::move(cur_step));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        std::unique_ptr<StatementNode> step_stmt = nullptr;
        if (step_stmts.size() == 1) {
            step_stmt = std::move(step_stmts[0]);
        } else if (step_stmts.size() > 1) {
            auto blk = std::make_unique<BlockStatementNode>();
            blk->statements = std::move(step_stmts);
            step_stmt = std::move(blk);
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing for header");

        auto body = parse_statement_or_block();
        return std::make_unique<ForStatementNode>(std::move(init_stmt), std::move(cond_expr), std::move(step_stmt), std::move(body));
    }

    // 6. While Loop
    if (match(TokenType::TOKEN_WHILE)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'while'");
        auto cond = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing while condition");
        auto body = parse_statement_or_block();
        return std::make_unique<WhileStatementNode>(std::move(cond), std::move(body));
    }

    // Do-While Loop (IEEE 1800-2023 §12.7.5)
    if (match(TokenType::TOKEN_DO)) {
        auto body = parse_statement_or_block();
        expect(TokenType::TOKEN_WHILE, "Expected 'while' after 'do' body");
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'while'");
        auto cond = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing while condition");
        match(TokenType::TOKEN_SEMICOLON);
        return std::make_unique<DoWhileStatementNode>(std::move(cond), std::move(body));
    }

    // 7. Repeat Loop
    if (match(TokenType::TOKEN_REPEAT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'repeat'");
        auto count = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing repeat count");
        auto body = parse_statement_or_block();

        std::function<bool(const StatementNode*)> has_timing_control = [&](const StatementNode* s) -> bool {
            if (!s) return false;
            if (dynamic_cast<const EventControlStatementNode*>(s) || dynamic_cast<const DelayStatementNode*>(s)) return true;
            if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                for (const auto& child : blk->statements) {
                    if (has_timing_control(child.get())) return true;
                }
            }
            return false;
        };

        std::function<std::unique_ptr<StatementNode>(const StatementNode*)> clone_timing_stmt = [&](const StatementNode* s) -> std::unique_ptr<StatementNode> {
            if (!s) return nullptr;
            if (auto ev = dynamic_cast<const EventControlStatementNode*>(s)) {
                return std::make_unique<EventControlStatementNode>(ev->edge, ev->signal_name);
            }
            if (auto del = dynamic_cast<const DelayStatementNode*>(s)) {
                return std::make_unique<DelayStatementNode>(del->delay, del->delay_expr ? del->delay_expr->clone() : nullptr);
            }
            if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                std::vector<std::unique_ptr<StatementNode>> cloned_list;
                for (const auto& child : blk->statements) {
                    cloned_list.push_back(clone_timing_stmt(child.get()));
                }
                return std::make_unique<BlockStatementNode>(std::move(cloned_list));
            }
            return nullptr;
        };

        bool timing = false;
        for (const auto& s : body) {
            if (has_timing_control(s.get())) {
                timing = true;
                break;
            }
        }
        if (timing) {
            if (auto num = dynamic_cast<NumberNode*>(count.get())) {
                uint64_t n = num->aval;
                std::vector<std::unique_ptr<StatementNode>> unrolled;
                for (uint64_t i = 0; i < n; ++i) {
                    for (const auto& s : body) {
                        auto c = clone_timing_stmt(s.get());
                        if (c) unrolled.push_back(std::move(c));
                    }
                }
                return std::make_unique<BlockStatementNode>(std::move(unrolled));
            }
        }

        return std::make_unique<RepeatStatementNode>(std::move(count), std::move(body));
    }

    // 8. System Tasks ($display / $monitor / $monitoron / $monitoroff)
    if (current.type == TokenType::TOKEN_MONITORON || current.type == TokenType::TOKEN_MONITOROFF) {
        bool mon_en = (current.type == TokenType::TOKEN_MONITORON);
        std::string origin_file = current.filename;
        size_t origin_line = current.line;
        advance();
        if (match(TokenType::TOKEN_LPAREN)) {
            expect(TokenType::TOKEN_RPAREN, "Expected ')' after $monitoron / $monitoroff");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $monitoron / $monitoroff");
        return std::make_unique<DisplayStatementNode>("", std::vector<std::unique_ptr<ExpressionNode>>(), false, false, origin_file, origin_line, 'd', true, mon_en);
    }

    if (current.type == TokenType::TOKEN_DISPLAY || current.type == TokenType::TOKEN_MONITOR ||
        current.type == TokenType::TOKEN_DISPLAYB || current.type == TokenType::TOKEN_DISPLAYO || current.type == TokenType::TOKEN_DISPLAYH ||
        current.type == TokenType::TOKEN_MONITORB || current.type == TokenType::TOKEN_MONITORO || current.type == TokenType::TOKEN_MONITORH ||
        current.type == TokenType::TOKEN_WRITE || current.type == TokenType::TOKEN_WRITEB ||
        current.type == TokenType::TOKEN_WRITEO || current.type == TokenType::TOKEN_WRITEH) {
        bool is_mon = (current.type == TokenType::TOKEN_MONITOR ||
                       current.type == TokenType::TOKEN_MONITORB ||
                       current.type == TokenType::TOKEN_MONITORO ||
                       current.type == TokenType::TOKEN_MONITORH);
        bool is_wr = (current.type == TokenType::TOKEN_WRITE ||
                      current.type == TokenType::TOKEN_WRITEB ||
                      current.type == TokenType::TOKEN_WRITEO ||
                      current.type == TokenType::TOKEN_WRITEH);
        char default_radix = 'd';
        if (current.type == TokenType::TOKEN_DISPLAYB || current.type == TokenType::TOKEN_MONITORB || current.type == TokenType::TOKEN_WRITEB) default_radix = 'b';
        else if (current.type == TokenType::TOKEN_DISPLAYO || current.type == TokenType::TOKEN_MONITORO || current.type == TokenType::TOKEN_WRITEO) default_radix = 'o';
        else if (current.type == TokenType::TOKEN_DISPLAYH || current.type == TokenType::TOKEN_MONITORH || current.type == TokenType::TOKEN_WRITEH) default_radix = 'h';

        std::string origin_file = current.filename;
        size_t origin_line = current.line;

        advance();
        bool has_lead_time = false;
        std::string fmt = "";
        std::vector<std::unique_ptr<ExpressionNode>> args;

        if (match(TokenType::TOKEN_LPAREN)) {
            if (!match(TokenType::TOKEN_RPAREN)) {
                auto parse_arg = [&]() -> std::unique_ptr<ExpressionNode> {
                    if (current.type == TokenType::TOKEN_COMMA || current.type == TokenType::TOKEN_RPAREN) {
                        return std::make_unique<StringNode>(" ");
                    }
                    return parse_expression();
                };

                if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "$time") {
                    has_lead_time = true;
                    advance();
                    if (match(TokenType::TOKEN_COMMA)) {
                        if (current.type == TokenType::TOKEN_STRING) {
                            fmt = current.text;
                            advance();
                        } else {
                            args.push_back(parse_arg());
                        }
                    }
                } else if (current.type == TokenType::TOKEN_STRING) {
                    fmt = current.text;
                    advance();
                } else {
                    args.push_back(parse_arg());
                }

                while (match(TokenType::TOKEN_COMMA)) {
                    args.push_back(parse_arg());
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $display / $monitor argument list");
            }
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $display / $monitor / $write");
        return std::make_unique<DisplayStatementNode>(fmt, std::move(args), is_mon, has_lead_time, origin_file, origin_line, default_radix, false, true, is_wr);
    }

    // System Task ($sformat)
    if (current.type == TokenType::TOKEN_SYS_SFORMAT) {
        std::string origin_file = current.filename;
        size_t origin_line = current.line;
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $sformat");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $sformat requires at least 2 arguments per IEEE 1800-2023 section 20.14");
        }
        auto target_expr = parse_expression();
        if (!match(TokenType::TOKEN_COMMA) || current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $sformat requires at least 2 arguments per IEEE 1800-2023 section 20.14");
        }
        auto fmt_expr = parse_expression();
        std::vector<std::unique_ptr<ExpressionNode>> args;
        while (match(TokenType::TOKEN_COMMA)) {
            args.push_back(parse_expression());
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $sformat argument list");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $sformat");
        return std::make_unique<SFormatStatementNode>(std::move(target_expr), std::move(fmt_expr), std::move(args), origin_file, origin_line);
    }

    // 9. $dumpfile
    if (match(TokenType::TOKEN_DUMPFILE)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $dumpfile");
        std::string fname = current.text;
        expect(TokenType::TOKEN_STRING, "Expected string literal inside $dumpfile(\"...\")");
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $dumpfile");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $dumpfile");
        return std::make_unique<DumpFileStatementNode>(fname);
    }

    // 10. $dumpvars
    if (match(TokenType::TOKEN_DUMPVARS)) {
        uint32_t levels = 0;
        if (match(TokenType::TOKEN_LPAREN)) {
            if (current.type == TokenType::TOKEN_NUMBER) {
                levels = (uint32_t)current.num_val;
                advance();
            }
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                advance();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $dumpvars");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $dumpvars");
        return std::make_unique<DumpVarsStatementNode>(levels);
    }

    // 11. $finish / $stop
    if (match(TokenType::TOKEN_FINISH) || match(TokenType::TOKEN_STOP)) {
        std::string origin_file = current.filename;
        size_t origin_line = current.line;
        if (match(TokenType::TOKEN_LPAREN)) {
            if (current.type != TokenType::TOKEN_RPAREN) {
                parse_expression();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $finish/$stop");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $finish/$stop");
        return std::make_unique<FinishStatementNode>(origin_file, origin_line);
    }

    if (match(TokenType::TOKEN_EXIT)) {
        std::string origin_file = current.filename;
        size_t origin_line = current.line;
        if (match(TokenType::TOKEN_LPAREN)) {
            if (current.type != TokenType::TOKEN_RPAREN) {
                parse_expression();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $exit");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $exit");
        return std::make_unique<ExitStatementNode>(origin_file, origin_line);
    }

    // Severity System Tasks: $fatal, $error, $warning, $info (§20.10)
    if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
        current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO) {
        TokenType task_tok = current.type;
        std::string origin_file = current.filename;
        size_t origin_line = current.line;
        advance();

        SeverityLevel lvl = SeverityLevel::INFO;
        if (task_tok == TokenType::TOKEN_FATAL) lvl = SeverityLevel::FATAL;
        else if (task_tok == TokenType::TOKEN_ERROR) lvl = SeverityLevel::ERROR;
        else if (task_tok == TokenType::TOKEN_WARNING) lvl = SeverityLevel::WARNING;
        else if (task_tok == TokenType::TOKEN_INFO) lvl = SeverityLevel::INFO;

        std::unique_ptr<ExpressionNode> finish_num = nullptr;
        std::string fmt = "";
        std::vector<std::unique_ptr<ExpressionNode>> args;

        if (match(TokenType::TOKEN_LPAREN)) {
            if (current.type != TokenType::TOKEN_RPAREN) {
                if (lvl == SeverityLevel::FATAL) {
                    if (current.type == TokenType::TOKEN_STRING) {
                        fmt = current.text;
                        advance();
                    } else {
                        finish_num = parse_expression();
                        if (match(TokenType::TOKEN_COMMA)) {
                            if (current.type == TokenType::TOKEN_STRING) {
                                fmt = current.text;
                                advance();
                            } else {
                                args.push_back(parse_expression());
                            }
                        }
                    }
                } else {
                    if (current.type == TokenType::TOKEN_STRING) {
                        fmt = current.text;
                        advance();
                    } else {
                        args.push_back(parse_expression());
                    }
                }

                while (match(TokenType::TOKEN_COMMA)) {
                    args.push_back(parse_expression());
                }
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing severity task argument list");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after severity task");
        return std::make_unique<SeverityTaskStatementNode>(lvl, std::move(finish_num), fmt, std::move(args), origin_file, origin_line);
    }

    // 12. If Statement
    if (current.type == TokenType::TOKEN_IF) {
        return parse_if_statement(DecisionModifier::NONE, current.filename, current.line);
    }

    // 13. Case / Casez / Casex Statement
    if (current.type == TokenType::TOKEN_CASE ||
        current.type == TokenType::TOKEN_CASEZ ||
        current.type == TokenType::TOKEN_CASEX) {
        return parse_case_statement(DecisionModifier::NONE, current.filename, current.line);
    }

    // 13.1. Randcase Statement (IEEE Std 1800-2023 §18.16)
    if (match(TokenType::TOKEN_RANDCASE)) {
        std::vector<RandCaseItem> items;
        std::string rc_file = current.filename;
        size_t rc_line = current.line;
        while (current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
            auto weight_expr = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' after randcase weight expression");
            auto stmt = parse_statement();
            items.push_back({std::move(weight_expr), std::move(stmt)});
        }
        expect(TokenType::TOKEN_ENDCASE, "Expected 'endcase' closing randcase statement");
        match(TokenType::TOKEN_SEMICOLON); // consume optional ';'
        auto rc_node = std::make_unique<RandCaseStatementNode>(std::move(items));
        rc_node->src_file = rc_file;
        rc_node->src_line = rc_line;
        return rc_node;
    }

    // 13.2. Randsequence Statement (IEEE Std 1800-2023 §18.17)
    if (match(TokenType::TOKEN_RANDSEQUENCE)) {
        in_randsequence_depth++;
        struct RSGuard {
            int& d;
            RSGuard(int& depth) : d(depth) {}
            ~RSGuard() { d--; }
        } rsg(in_randsequence_depth);

        auto rseq = std::make_unique<RandSequenceStatementNode>();
        rseq->src_file = current.filename;
        rseq->src_line = current.line;

        if (match(TokenType::TOKEN_LPAREN)) {
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                rseq->top_production = current.text;
                advance();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' after randsequence main production");
        }

        auto parse_prod_item = [&]() -> RandSeqProdItem {
            RandSeqProdItem item;
            if (match(TokenType::TOKEN_LBRACE)) {
                item.is_action_block = true;
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    item.action_stmts.push_back(parse_statement());
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing action block");
            } else {
                item.is_action_block = false;
                item.prod_name = current.text;
                advance();
                if (match(TokenType::TOKEN_LPAREN)) {
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        item.args.push_back(parse_expression());
                        if (!match(TokenType::TOKEN_COMMA)) break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' after production arguments");
                }
            }
            return item;
        };

        while (current.type != TokenType::TOKEN_ENDSEQUENCE && current.type != TokenType::TOKEN_EOF) {
            RandSeqRule rule;
            std::string first_id = current.text;
            advance();

            if (first_id == "void" || first_id == "int" || first_id == "logic" || first_id == "bit" ||
                first_id == "byte" || first_id == "shortint" || first_id == "longint" || first_id == "string") {
                rule.return_type = first_id;
                rule.name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected production name after return type");
            } else {
                rule.name = first_id;
            }

            if (match(TokenType::TOKEN_LPAREN)) {
                while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                    std::string ptype = current.text;
                    advance();
                    std::string pname = current.text;
                    advance();
                    rule.formals.push_back({ptype, pname});
                    if (!match(TokenType::TOKEN_COMMA)) break;
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after production formal parameters");
            }

            expect(TokenType::TOKEN_COLON, "Expected ':' after production name");

            if (match(TokenType::TOKEN_IF)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if' in production");
                rule.if_cond = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after 'if' condition in production");
                rule.then_items.push_back(parse_prod_item());
                if (match(TokenType::TOKEN_ELSE)) {
                    rule.else_items.push_back(parse_prod_item());
                }
                match(TokenType::TOKEN_SEMICOLON);
                rule.kind = RandSeqRuleKind::IF_ELSE;
            } else if (match(TokenType::TOKEN_CASE)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'case' in production");
                rule.case_expr = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after 'case' expression in production");
                while (current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
                    RandSeqCaseItem ci;
                    if (match(TokenType::TOKEN_DEFAULT)) {
                        ci.is_default = true;
                        match(TokenType::TOKEN_COLON);
                        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
                            ci.items.push_back(parse_prod_item());
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                    } else {
                        ci.is_default = false;
                        ci.exprs.push_back(parse_expression());
                        while (match(TokenType::TOKEN_COMMA)) {
                            ci.exprs.push_back(parse_expression());
                        }
                        expect(TokenType::TOKEN_COLON, "Expected ':' after case expression");
                        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
                            ci.items.push_back(parse_prod_item());
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                    }
                    rule.case_items.push_back(std::move(ci));
                }
                expect(TokenType::TOKEN_ENDCASE, "Expected 'endcase' closing case production");
                match(TokenType::TOKEN_SEMICOLON);
                rule.kind = RandSeqRuleKind::CASE;
            } else if (match(TokenType::TOKEN_REPEAT)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'repeat' in production");
                rule.repeat_count = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after 'repeat' count in production");
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDSEQUENCE && current.type != TokenType::TOKEN_EOF) {
                    rule.repeat_items.push_back(parse_prod_item());
                }
                match(TokenType::TOKEN_SEMICOLON);
                rule.kind = RandSeqRuleKind::REPEAT;
            } else {
                rule.kind = RandSeqRuleKind::NORMAL;
                while (true) {
                    RandSeqBranch branch;
                    if (current.type == TokenType::TOKEN_RAND && peek_token().type == TokenType::TOKEN_JOIN) {
                        advance(); advance();
                        branch.is_rand_join = true;
                        if (match(TokenType::TOKEN_LPAREN)) {
                            branch.rand_join_prob = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' after rand join probability");
                        }
                    }
                    while (current.type != TokenType::TOKEN_SEMICOLON &&
                           current.type != TokenType::TOKEN_OR_BIT &&
                           current.type != TokenType::TOKEN_COLON_EQ &&
                           current.type != TokenType::TOKEN_ENDSEQUENCE &&
                           current.type != TokenType::TOKEN_EOF) {
                        branch.items.push_back(parse_prod_item());
                    }
                    if (match(TokenType::TOKEN_COLON_EQ)) {
                        branch.weight = parse_unary();
                    }
                    rule.branches.push_back(std::move(branch));
                    if (match(TokenType::TOKEN_OR_BIT)) {
                        continue;
                    }
                    break;
                }
                match(TokenType::TOKEN_SEMICOLON);
            }
            rseq->rules.push_back(std::move(rule));
        }

        expect(TokenType::TOKEN_ENDSEQUENCE, "Expected 'endsequence' closing randsequence statement");
        match(TokenType::TOKEN_SEMICOLON);

        std::unordered_set<std::string> defined_prods;
        for (const auto& r : rseq->rules) {
            defined_prods.insert(r.name);
        }
        for (const auto& r : rseq->rules) {
            auto check_items = [&](const std::vector<RandSeqProdItem>& items) {
                for (const auto& it : items) {
                    if (!it.is_action_block) {
                        if (!defined_prods.count(it.prod_name)) {
                            throw std::runtime_error("Undefined production '" + it.prod_name + "' in randsequence per IEEE 1800-2023 18.17");
                        }
                    }
                }
            };
            if (r.kind == RandSeqRuleKind::IF_ELSE) {
                check_items(r.then_items);
                check_items(r.else_items);
            } else if (r.kind == RandSeqRuleKind::CASE) {
                for (const auto& ci : r.case_items) check_items(ci.items);
            } else if (r.kind == RandSeqRuleKind::REPEAT) {
                check_items(r.repeat_items);
            } else {
                for (const auto& b : r.branches) check_items(b.items);
            }
        }

        auto check_expr_vars = [&](ExpressionNode* expr) {
            std::function<void(ExpressionNode*)> walk = [&](ExpressionNode* e) {
                if (!e) return;
                if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                    if (!is_declared_variable(id->name)) {
                        throw std::runtime_error("Variable '" + id->name + "' not declared in randsequence per IEEE 1800-2023 18.17");
                    }
                } else if (auto bin = dynamic_cast<BinaryOpNode*>(e)) {
                    walk(bin->lhs.get()); walk(bin->rhs.get());
                } else if (auto un = dynamic_cast<UnaryOpNode*>(e)) {
                    walk(un->operand.get());
                }
            };
            walk(expr);
        };
        for (const auto& r : rseq->rules) {
            if (r.if_cond) check_expr_vars(r.if_cond.get());
            if (r.case_expr) check_expr_vars(r.case_expr.get());
            if (r.repeat_count) check_expr_vars(r.repeat_count.get());
        }

        return rseq;
    }

    // 13.5. Procedural Continuous Assignments (IEEE Std 1800-2023 §10.4.2)
    if (match(TokenType::TOKEN_ASSIGN)) {
        std::string target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in procedural assign");
        while (match(TokenType::TOKEN_DOT)) {
            target += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in procedural assign target");
        }
        expect(TokenType::TOKEN_EQUAL, "Expected '=' in procedural assign");
        auto rhs = parse_expression();
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after procedural assign");
        return std::make_unique<ProceduralAssignNode>(target, std::move(rhs));
    }

    if (match(TokenType::TOKEN_DEASSIGN)) {
        std::string target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in procedural deassign");
        while (match(TokenType::TOKEN_DOT)) {
            target += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in procedural deassign target");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after procedural deassign");
        return std::make_unique<ProceduralDeassignNode>(target);
    }

    if (match(TokenType::TOKEN_FORCE)) {
        std::string target = "";
        if (match(TokenType::TOKEN_LBRACE)) {
            target = "{";
            while (true) {
                std::string t = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in force concatenation");
                while (match(TokenType::TOKEN_DOT)) {
                    t += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in force concatenation target");
                }
                target += t;
                if (match(TokenType::TOKEN_COMMA)) {
                    target += ",";
                    continue;
                }
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing force concatenation");
        } else {
            target = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in force");
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    target += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in force target");
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto idx = parse_expression();
                    if (match(TokenType::TOKEN_COLON) || match(TokenType::TOKEN_PLUS_COLON) || match(TokenType::TOKEN_MINUS_COLON)) {
                        auto lsb = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in force target");
                }
            }
        }
        expect(TokenType::TOKEN_EQUAL, "Expected '=' in force");
        auto rhs = parse_expression();
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after force");
        return std::make_unique<ProceduralAssignNode>(target, std::move(rhs));
    }

    if (match(TokenType::TOKEN_RELEASE)) {
        std::string target = "";
        if (match(TokenType::TOKEN_LBRACE)) {
            target = "{";
            while (true) {
                std::string t = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in release concatenation");
                while (match(TokenType::TOKEN_DOT)) {
                    t += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in release concatenation target");
                }
                target += t;
                if (match(TokenType::TOKEN_COMMA)) {
                    target += ",";
                    continue;
                }
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing release concatenation");
        } else {
            target = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected target variable identifier in release");
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    target += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in release target");
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto idx = parse_expression();
                    if (match(TokenType::TOKEN_COLON) || match(TokenType::TOKEN_PLUS_COLON) || match(TokenType::TOKEN_MINUS_COLON)) {
                        auto lsb = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in release target");
                }
            }
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after release");
        return std::make_unique<ProceduralDeassignNode>(target);
    }

    // 14. Multi-target concatenation assignment ({a, b} = expr; or { >> {a, b}} = expr;)
    if (match(TokenType::TOKEN_LBRACE)) {
        if (current.type == TokenType::TOKEN_SHR || current.type == TokenType::TOKEN_SHL) {
            bool is_shr = (current.type == TokenType::TOKEN_SHR);
            advance();
            StreamDirection dir = is_shr ? StreamDirection::LEFT_TO_RIGHT : StreamDirection::RIGHT_TO_LEFT;
            std::unique_ptr<ExpressionNode> slice_sz = nullptr;
            if (current.type != TokenType::TOKEN_LBRACE) {
                if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "byte") {
                    advance();
                    slice_sz = std::make_unique<NumberNode>(8ULL, 32);
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortint") {
                    advance();
                    slice_sz = std::make_unique<NumberNode>(16ULL, 32);
                } else if (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int")) {
                    advance();
                    slice_sz = std::make_unique<NumberNode>(32ULL, 32);
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "longint") {
                    advance();
                    slice_sz = std::make_unique<NumberNode>(64ULL, 32);
                } else if (current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_LOGIC) {
                    advance();
                    slice_sz = std::make_unique<NumberNode>(1ULL, 32);
                } else {
                    slice_sz = parse_expression();
                }
            } else {
                slice_sz = std::make_unique<NumberNode>(1ULL, 32);
            }
            expect(TokenType::TOKEN_LBRACE, "Expected '{' in streaming concatenation");
            std::vector<std::unique_ptr<ExpressionNode>> items;
            while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                auto item_expr = parse_expression();
                if (match(TokenType::TOKEN_WITH) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "with")) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                    expect(TokenType::TOKEN_LBRACKET, "Expected '[' after 'with' in stream expression");
                    parse_expression();
                    if (match(TokenType::TOKEN_PLUS_COLON) || match(TokenType::TOKEN_MINUS_COLON) || match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in with range");
                }
                items.push_back(std::move(item_expr));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation items");
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation");

            auto stream_node = std::make_unique<StreamingConcatNode>(dir, std::move(slice_sz), std::move(items));

            if (match(TokenType::TOKEN_LE)) {
            if (in_final_procedure) {
                throw std::runtime_error("Nonblocking assignment '<=' is illegal in a final procedure per IEEE 1800-2023 section 9.2.3");
            }
                if (in_final_procedure) {
                    throw std::runtime_error("Nonblocking assignment '<=' is illegal in a final procedure per IEEE 1800-2023 section 9.2.3");
                }
                uint64_t intra_delay = 0;
                bool has_intra_ev = false;
                EdgeType intra_edge = EdgeType::LEVEL;
                std::string intra_sig = "";
                parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after streaming assignment");
                auto node = std::make_unique<NonBlockingAssignNode>("", std::move(rhs), intra_delay);
                node->stream_lhs = std::move(stream_node);
                if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                return node;
            } else {
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in streaming assignment");
                uint64_t intra_delay = 0;
                bool has_intra_ev = false;
                EdgeType intra_edge = EdgeType::LEVEL;
                std::string intra_sig = "";
                parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after streaming assignment");
                auto node = std::make_unique<BlockingAssignNode>("", std::move(rhs), nullptr, intra_delay);
                node->stream_lhs = std::move(stream_node);
                if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                return node;
            }
        }

        std::vector<std::string> targets;
        std::vector<std::unique_ptr<ExpressionNode>> target_exprs;
        while (true) {
            std::string t = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in concatenation target list");
            while (match(TokenType::TOKEN_DOT)) {
                t += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in concatenation target");
            }
            std::unique_ptr<ExpressionNode> target_expr = nullptr;
            if (match(TokenType::TOKEN_LBRACKET)) {
                auto idx_expr = parse_expression();
                if (match(TokenType::TOKEN_PLUS_COLON)) {
                    auto w_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                    inode->is_plus_colon = true;
                    target_expr = std::move(inode);
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    auto w_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                    inode->is_minus_colon = true;
                    target_expr = std::move(inode);
                } else if (match(TokenType::TOKEN_COLON)) {
                    auto lsb_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(lsb_expr));
                    inode->is_part_select = true;
                    target_expr = std::move(inode);
                } else {
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    target_expr = std::make_unique<IndexSelectNode>(t, std::move(idx_expr));
                }
            } else {
                target_expr = std::make_unique<IdentifierNode>(t);
            }
            targets.push_back(t);
            target_exprs.push_back(std::move(target_expr));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing concatenation target list");
        bool is_nba = false;
        std::string op_str = "";
        if (match(TokenType::TOKEN_LE)) {
            is_nba = true;
        } else if (match(TokenType::TOKEN_PLUS_EQUAL)) op_str = "+";
        else if (match(TokenType::TOKEN_MINUS_EQUAL)) op_str = "-";
        else if (match(TokenType::TOKEN_STAR_EQUAL)) op_str = "*";
        else if (match(TokenType::TOKEN_SLASH_EQUAL)) op_str = "/";
        else if (match(TokenType::TOKEN_PERCENT_EQUAL)) op_str = "%";
        else if (match(TokenType::TOKEN_AND_EQUAL)) op_str = "&";
        else if (match(TokenType::TOKEN_OR_EQUAL)) op_str = "|";
        else if (match(TokenType::TOKEN_XOR_EQUAL)) op_str = "^";
        else if (match(TokenType::TOKEN_SHL_EQUAL)) op_str = "<<";
        else if (match(TokenType::TOKEN_SHR_EQUAL)) op_str = ">>";
        else if (match(TokenType::TOKEN_ASHR_EQUAL)) op_str = ">>>";
        else if (match(TokenType::TOKEN_ASHL_EQUAL)) op_str = "<<<";
        else {
            expect(TokenType::TOKEN_EQUAL, "Expected '=' or '<=' in concatenation assignment");
        }
        
        uint64_t intra_delay = 0;
        bool has_intra_ev = false;
        EdgeType intra_edge = EdgeType::LEVEL;
        std::string intra_sig = "";
        parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

        auto rhs = parse_expression();
        if (!op_str.empty()) {
            std::vector<std::unique_ptr<ExpressionNode>> lhs_elems;
            for (const auto& te : target_exprs) {
                lhs_elems.push_back(te->clone());
            }
            auto lhs_cat = std::make_unique<ConcatNode>(std::move(lhs_elems));
            auto bnode = std::make_unique<BinaryOpNode>(op_str, std::move(lhs_cat), std::move(rhs));
            bnode->is_compound_assign = true;
            rhs = std::move(bnode);
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after concatenation assignment");
        if (is_nba) {
            auto node = std::make_unique<NonBlockingAssignNode>(targets, std::move(rhs), intra_delay);
            node->lhs_target_exprs = std::move(target_exprs);
            if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
            return node;
        } else {
            auto node = std::make_unique<BlockingAssignNode>(targets, std::move(rhs), intra_delay);
            node->lhs_target_exprs = std::move(target_exprs);
            if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
            return node;
        }
    }

    if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || current.type == TokenType::TOKEN_EXPECT || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
        return parse_assert_property(stmt_label);
    }

    if (match(TokenType::TOKEN_CAST)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $cast");
        auto dest = parse_expression();
        expect(TokenType::TOKEN_COMMA, "Expected ',' in $cast(dest, src)");
        auto src = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $cast");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $cast statement");
        return std::make_unique<SysCastStatementNode>(std::move(dest), std::move(src));
    }

    if (match(TokenType::TOKEN_VOID)) {
        expect(TokenType::TOKEN_APOSTROPHE, "Expected ''' after void in cast");
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after void'");
        auto expr = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing void'(...)");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after void'(...)");
        return std::make_unique<VoidCastStatementNode>(std::move(expr));
    }

    handled = false;
    return nullptr;
}

void Parser::parse_intra_timing(uint64_t& intra_delay, bool& has_intra_ev, EdgeType& intra_edge, std::string& intra_sig) {
    if (match(TokenType::TOKEN_HASH)) {
        intra_delay = current.num_val;
        expect(TokenType::TOKEN_NUMBER, "Expected numerical intra-assignment delay value");
    } else if (match(TokenType::TOKEN_CYCLE_DELAY)) {
        if (current.type == TokenType::TOKEN_NUMBER) {
            intra_delay = current.num_val;
            advance();
        } else if (match(TokenType::TOKEN_LPAREN)) {
            int pdepth = 1;
            while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                advance();
            }
            intra_delay = 1;
        } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
            advance();
            intra_delay = 1;
        }
    } else if (match(TokenType::TOKEN_REPEAT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'repeat' in intra-assignment event control");
        auto rpt_cnt = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' after repeat expression");
        expect(TokenType::TOKEN_AT, "Expected '@' after repeat(...) in intra-assignment event control");
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@' in intra-assignment event control");
        if (match(TokenType::TOKEN_POSEDGE)) intra_edge = EdgeType::POSEDGE;
        else if (match(TokenType::TOKEN_NEGEDGE)) intra_edge = EdgeType::NEGEDGE;
        intra_sig = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in intra-assignment event control");
        while (match(TokenType::TOKEN_DOT)) {
            intra_sig += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in intra-assignment event control");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing intra-assignment event control");
        has_intra_ev = true;
    } else if (match(TokenType::TOKEN_AT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@' in intra-assignment event control");
        if (match(TokenType::TOKEN_POSEDGE)) intra_edge = EdgeType::POSEDGE;
        else if (match(TokenType::TOKEN_NEGEDGE)) intra_edge = EdgeType::NEGEDGE;
        intra_sig = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in intra-assignment event control");
        while (match(TokenType::TOKEN_DOT)) {
            intra_sig += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in intra-assignment event control");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing intra-assignment event control");
        has_intra_ev = true;
    }
}
