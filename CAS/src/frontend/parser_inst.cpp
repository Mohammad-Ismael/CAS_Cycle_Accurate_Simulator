#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

bool Parser::parse_module_inst_or_proc_item(ModuleNode* mod, bool is_prog) {
            if (match(TokenType::TOKEN_ASSIGN)) {
                std::string assign_drive0 = "";
                std::string assign_drive1 = "";
                if (match(TokenType::TOKEN_LPAREN)) {
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        if (current.text == "pull1") assign_drive1 = "Pu1";
                        else if (current.text == "pull0") assign_drive0 = "Pu0";
                        else if (current.text == "strong1") assign_drive1 = "St1";
                        else if (current.text == "strong0") assign_drive0 = "St0";
                        else if (current.text == "supply1") assign_drive1 = "Su1";
                        else if (current.text == "supply0") assign_drive0 = "Su0";
                        else if (current.text == "weak1") assign_drive1 = "We1";
                        else if (current.text == "weak0") assign_drive0 = "We0";
                        else if (current.text == "highz1") assign_drive1 = "HiZ";
                        else if (current.text == "highz0") assign_drive0 = "HiZ";
                        advance();
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' after drive strength in assign");
                }
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' after delay in assign");
                    } else {
                        advance();
                    }
                }
                while (true) {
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
                                items.push_back(parse_expression());
                                if (match(TokenType::TOKEN_COMMA)) continue;
                                break;
                            }
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation items");
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation");
                            expect(TokenType::TOKEN_EQUAL, "Expected '=' in continuous assign statement");
                            auto rhs = parse_expression();
                            auto ca = std::make_unique<ContinuousAssignNode>("", std::move(rhs));
                            ca->stream_target = std::make_unique<StreamingConcatNode>(dir, std::move(slice_sz), std::move(items));
                            mod->continuous_assigns.push_back(std::move(ca));
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }

                        // Multi-target concatenation assignment: assign { a, b, ... } = rhs;
                        std::vector<std::string> concat_targets;
                        std::vector<std::unique_ptr<ExpressionNode>> concat_target_exprs;
                        while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                            std::string t = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in concatenation target list");
                            while (match(TokenType::TOKEN_DOT)) {
                                t += "." + current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in concat target");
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
                            concat_targets.push_back(t);
                            concat_target_exprs.push_back(std::move(target_expr));
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing concatenation target list");
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in continuous assign statement");
                        auto rhs = parse_expression();
                        auto ca = std::make_unique<ContinuousAssignNode>("", std::move(rhs));
                        ca->concat_targets = std::move(concat_targets);
                        ca->concat_target_exprs = std::move(concat_target_exprs);
                        mod->continuous_assigns.push_back(std::move(ca));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    std::string target = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected target identifier in assign");
                    while (match(TokenType::TOKEN_DOT)) {
                        target += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in assign target");
                    }
                    std::unique_ptr<ExpressionNode> target_idx = nullptr;
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        auto idx_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(w_expr));
                            inode->is_plus_colon = true;
                            target_idx = std::move(inode);
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(w_expr));
                            inode->is_minus_colon = true;
                            target_idx = std::move(inode);
                        } else if (match(TokenType::TOKEN_COLON)) {
                            auto lsb_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(lsb_expr));
                            inode->is_part_select = true;
                            target_idx = std::move(inode);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            target_idx = std::make_unique<IndexSelectNode>(target, std::move(idx_expr));
                        }
                        if (match(TokenType::TOKEN_LBRACKET)) {
                            if (auto inode = dynamic_cast<IndexSelectNode*>(target_idx.get())) {
                                inode->has_bit_select = true;
                                inode->bit_msb_expr = parse_expression();
                                if (match(TokenType::TOKEN_PLUS_COLON)) {
                                    inode->bit_lsb_expr = parse_expression();
                                    inode->is_plus_colon = true;
                                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                    inode->bit_lsb_expr = parse_expression();
                                    inode->is_minus_colon = true;
                                } else if (match(TokenType::TOKEN_COLON)) {
                                    inode->bit_lsb_expr = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select in assign target");
                                while (match(TokenType::TOKEN_LBRACKET)) {
                                    auto extra = parse_expression();
                                    if (match(TokenType::TOKEN_COLON)) {
                                        auto lsb = parse_expression();
                                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                                        inode->extra_indices.push_back(std::move(part_node));
                                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                        auto w = parse_expression();
                                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                                        part_node->is_plus_colon = true;
                                        inode->extra_indices.push_back(std::move(part_node));
                                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                        auto w = parse_expression();
                                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                                        part_node->is_minus_colon = true;
                                        inode->extra_indices.push_back(std::move(part_node));
                                    } else {
                                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index in assign target");
                                        inode->extra_indices.push_back(std::move(extra));
                                    }
                                }
                            }
                        }
                    }
                    std::string member_name = "";
                    std::unique_ptr<ExpressionNode> member_msb = nullptr;
                    std::unique_ptr<ExpressionNode> member_lsb = nullptr;
                    bool has_mem_sel = false;
                    bool is_part_sel = false;
                    bool is_indexed_part_sel = false;
                    bool is_plus_c = true;
                    while (match(TokenType::TOKEN_DOT)) {
                        if (!member_name.empty()) member_name += ".";
                        member_name += current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in assign target");
                        if (match(TokenType::TOKEN_LBRACKET)) {
                            has_mem_sel = true;
                            member_msb = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                is_part_sel = true;
                                member_lsb = parse_expression();
                            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                is_part_sel = true;
                                is_indexed_part_sel = true;
                                is_plus_c = true;
                                member_lsb = parse_expression();
                            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                is_part_sel = true;
                                is_indexed_part_sel = true;
                                is_plus_c = false;
                                member_lsb = parse_expression();
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member select in assign target");
                        }
                    }
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in assign statement");
                    auto rhs = parse_expression();
                    std::string var_type = "";
                    for (const auto& s : mod->signals) {
                        if (s.name == target) {
                            var_type = s.type_name;
                            break;
                        }
                    }
                    if (!var_type.empty() && get_enum_typedef(var_type) != nullptr) {
                        if (dynamic_cast<NumberNode*>(rhs.get()) || dynamic_cast<BinaryOpNode*>(rhs.get())) {
                            throw std::runtime_error("Assigning numerical expression to enum variable '" + target + "' without explicit cast is illegal per IEEE 1800-2023 6.19.3/6.19.4");
                        }
                    }
                    auto ca = std::make_unique<ContinuousAssignNode>(target, std::move(rhs));
                    ca->drive0 = assign_drive0;
                    ca->drive1 = assign_drive1;
                    ca->target_index_expr = std::move(target_idx);
                    ca->member_name = member_name;
                    ca->has_member_select = has_mem_sel;
                    ca->is_part_select = is_part_sel;
                    ca->is_indexed_part_select = is_indexed_part_sel;
                    ca->is_plus_colon = is_plus_c;
                    ca->member_msb_expr = std::move(member_msb);
                    ca->member_lsb_expr = std::move(member_lsb);
                    mod->continuous_assigns.push_back(std::move(ca));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assign");
                return true;
            }

            if (match(TokenType::TOKEN_GENVAR)) {
                while (true) {
                    std::string gname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar identifier");
                    mod->genvars.insert(gname);
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after genvar declaration");
                return true;
            }

            if (match(TokenType::TOKEN_GENERATE)) {
                while (current.type != TokenType::TOKEN_ENDGENERATE && current.type != TokenType::TOKEN_EOF) {
                    parse_generate_item(mod, nullptr);
                }
                expect(TokenType::TOKEN_ENDGENERATE, "Expected 'endgenerate'");
                return true;
            }

            if (current.type == TokenType::TOKEN_FOR) {
                mod->generate_nodes.push_back(parse_generate_for(mod));
                return true;
            }

            if (current.type == TokenType::TOKEN_IF) {
                mod->generate_nodes.push_back(parse_generate_if(mod));
                return true;
            }

            if (current.type == TokenType::TOKEN_CASE) {
                mod->generate_nodes.push_back(parse_generate_case(mod));
                return true;
            }

            if (current.type == TokenType::TOKEN_UNIQUE || current.type == TokenType::TOKEN_UNIQUE0 || current.type == TokenType::TOKEN_PRIORITY) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '" + current.text + "' modifier is not permitted outside procedural or generate block statements per IEEE 1800-2023 section 12.5");
            }

            if (match(TokenType::TOKEN_DEFPARAM)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: defparam statement is illegal in program scope per IEEE 1800-2023 section 24.3");
                }
                while (true) {
                    std::string hier_path = current.text;
                    std::string cur_file = current.filename;
                    size_t cur_line = current.line;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected hierarchical identifier in defparam");
                    while (match(TokenType::TOKEN_DOT)) {
                        hier_path += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in defparam");
                    }
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in defparam assignment");
                    auto expr = parse_expression();
                    mod->defparams.push_back(DefparamItemNode(hier_path, std::move(expr), cur_file, cur_line));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after defparam statement");
                return true;
            }

            if (match(TokenType::TOKEN_ALIAS)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'alias' construct is not permitted in program scope per IEEE 1800-2023 section 24.3");
                }
                std::string cur_file = current.filename;
                size_t cur_line = current.line;
                std::vector<std::unique_ptr<ExpressionNode>> aliased_exprs;
                aliased_exprs.push_back(parse_net_lvalue());
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in alias statement");
                aliased_exprs.push_back(parse_net_lvalue());
                while (match(TokenType::TOKEN_EQUAL)) {
                    aliased_exprs.push_back(parse_net_lvalue());
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after alias statement");
                mod->aliases.push_back(std::make_unique<AliasStatementNode>(std::move(aliased_exprs), cur_file, cur_line));
                return true;
            }

            bool is_builtin_gate = (current.type == TokenType::TOKEN_GATE_AND  || current.type == TokenType::TOKEN_GATE_OR   ||
                                    current.type == TokenType::TOKEN_GATE_XOR  || current.type == TokenType::TOKEN_GATE_NAND ||
                                    current.type == TokenType::TOKEN_GATE_NOR  || current.type == TokenType::TOKEN_GATE_XNOR ||
                                    current.type == TokenType::TOKEN_GATE_NOT  || current.type == TokenType::TOKEN_GATE_BUF   ||
                                    current.type == TokenType::TOKEN_GATE_BUFIF0 || current.type == TokenType::TOKEN_GATE_BUFIF1 ||
                                    current.type == TokenType::TOKEN_GATE_NOTIF0 || current.type == TokenType::TOKEN_GATE_NOTIF1 ||
                                    current.type == TokenType::TOKEN_OR);
            bool is_udp_inst = (current.type == TokenType::TOKEN_IDENTIFIER && Parser::global_udp_defs.find(current.text) != Parser::global_udp_defs.end());

            if (is_builtin_gate || is_udp_inst) {
                GateType gt = GateType::AND;
                std::string udp_type = "";
                if (is_udp_inst) {
                    gt = GateType::UDP;
                    udp_type = current.text;
                } else if (current.type == TokenType::TOKEN_GATE_OR || current.type == TokenType::TOKEN_OR) gt = GateType::OR;
                else if (current.type == TokenType::TOKEN_GATE_XOR) gt = GateType::XOR;
                else if (current.type == TokenType::TOKEN_GATE_NAND) gt = GateType::NAND;
                else if (current.type == TokenType::TOKEN_GATE_NOR) gt = GateType::NOR;
                else if (current.type == TokenType::TOKEN_GATE_XNOR) gt = GateType::XNOR;
                else if (current.type == TokenType::TOKEN_GATE_NOT) gt = GateType::NOT;
                else if (current.type == TokenType::TOKEN_GATE_BUF) gt = GateType::BUF;
                else if (current.type == TokenType::TOKEN_GATE_BUFIF0) gt = GateType::BUFIF0;
                else if (current.type == TokenType::TOKEN_GATE_BUFIF1) gt = GateType::BUFIF1;
                else if (current.type == TokenType::TOKEN_GATE_NOTIF0) gt = GateType::NOTIF0;
                else if (current.type == TokenType::TOKEN_GATE_NOTIF1) gt = GateType::NOTIF1;
                advance();

                // Optional gate delay: #delay or #(delay) or #(d1, d2)
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing gate delay");
                    } else {
                        parse_expression();
                    }
                }

                while (true) {
                    std::string inst_name = "";
                    if (current.type == TokenType::TOKEN_IDENTIFIER) {
                        inst_name = current.text;
                        advance();
                    } else {
                        inst_name = "gate_" + std::to_string(mod->gates.size());
                    }

                    if (match(TokenType::TOKEN_LBRACKET)) {
                        while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in gate instance array range");
                    }

                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in gate instance");
                    std::vector<std::unique_ptr<ExpressionNode>> all_exprs;
                    while (true) {
                        all_exprs.push_back(parse_expression());
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing gate instance");

                    if (gt == GateType::BUF || gt == GateType::NOT) {
                        if (all_exprs.size() >= 2) {
                            auto in_expr = std::move(all_exprs.back());
                            all_exprs.pop_back();
                            for (size_t gi = 0; gi < all_exprs.size(); ++gi) {
                                std::vector<std::unique_ptr<ExpressionNode>> ins;
                                ins.push_back(in_expr->clone());
                                std::string g_name = (all_exprs.size() == 1) ? inst_name : (inst_name + "_" + std::to_string(gi));
                                auto gate = std::make_unique<GatePrimitiveNode>(gt, std::move(all_exprs[gi]), std::move(ins), g_name, udp_type);
                                mod->gates.push_back(std::move(gate));
                            }
                        }
                    } else {
                        if (!all_exprs.empty()) {
                            auto out_expr = std::move(all_exprs.front());
                            all_exprs.erase(all_exprs.begin());
                            auto gate = std::make_unique<GatePrimitiveNode>(gt, std::move(out_expr), std::move(all_exprs), inst_name, udp_type);
                            mod->gates.push_back(std::move(gate));
                        }
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after gate instance");
                return true;
            }

            if (current.type == TokenType::TOKEN_SPECIFY) {
                if (mod->is_interface) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside interface per IEEE 1800-2023 section 32");
                }
                if (mod->is_program) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside program per IEEE 1800-2023 section 32");
                }
                advance(); // consume 'specify'
                while (current.type != TokenType::TOKEN_ENDSPECIFY && current.type != TokenType::TOKEN_EOF) {
                    std::unique_ptr<ExpressionNode> cond_expr = nullptr;
                    if (match(TokenType::TOKEN_IF)) {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if' in specify block");
                        cond_expr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' after condition in specify block");
                    } else if (match(TokenType::TOKEN_IFNONE)) {
                        // ifnone path
                    }

                    if (match(TokenType::TOKEN_LPAREN)) {
                        std::vector<std::string> sources;
                        while (true) {
                            sources.push_back(current.text);
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected source terminal in path declaration");
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }

                        bool is_full_conn = false;
                        if (match(TokenType::TOKEN_FAT_ARROW)) {
                            is_full_conn = false;
                        } else if (match(TokenType::TOKEN_STAR_ARROW)) {
                            is_full_conn = true;
                        } else {
                            expect(TokenType::TOKEN_FAT_ARROW, "Expected '=>' or '*>' in path declaration");
                        }

                        std::vector<std::string> dests;
                        while (true) {
                            dests.push_back(current.text);
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected destination terminal in path declaration");
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing path terminals");
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in path delay assignment");

                        std::unique_ptr<ExpressionNode> delay_expr = nullptr;
                        if (match(TokenType::TOKEN_LPAREN)) {
                            delay_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing delay value");
                        } else {
                            delay_expr = parse_expression();
                        }
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after path delay declaration");

                        auto path_node = std::make_shared<PathDelayNode>();
                        path_node->sources = std::move(sources);
                        path_node->destinations = std::move(dests);
                        path_node->is_full_connection = is_full_conn;
                        path_node->cond_expr = std::move(cond_expr);
                        path_node->delay_expr = std::move(delay_expr);
                        mod->path_delays.push_back(path_node);
                    } else if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
                               current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
                        auto parse_tc_event = [&]() -> TimingCheckEvent {
                            TimingCheckEvent ev;
                            if (match(TokenType::TOKEN_POSEDGE)) {
                                ev.edge = TimingCheckEdge::POSEDGE;
                            } else if (match(TokenType::TOKEN_NEGEDGE)) {
                                ev.edge = TimingCheckEdge::NEGEDGE;
                            } else {
                                ev.edge = TimingCheckEdge::ANY;
                            }
                            std::string sig = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in timing check event");
                            while (match(TokenType::TOKEN_DOT)) {
                                sig += "." + current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in timing check event");
                            }
                            ev.signal_name = sig;
                            return ev;
                        };

                        if (match(TokenType::TOKEN_SYS_SETUP)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::SETUP;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $setup");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $setup");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $setup");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $setup");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $setup");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $setup");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_HOLD)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::HOLD;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $hold");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $hold");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $hold");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $hold");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $hold");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $hold");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_WIDTH)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::WIDTH;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $width");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $width");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->threshold_expr = parse_expression();
                                if (match(TokenType::TOKEN_COMMA)) {
                                    tc->notifier_name = current.text;
                                    expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $width");
                                }
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $width");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $width");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_RECOVERY)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::RECOVERY;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $recovery");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $recovery");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $recovery");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $recovery");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $recovery");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $recovery");
                            mod->timing_checks.push_back(tc);
                        }
                    } else {
                        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDSPECIFY && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                    }
                }
                expect(TokenType::TOKEN_ENDSPECIFY, "Expected 'endspecify'");
                return true;
            }

            if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
                current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: timing check system task '" + current.text + "' is not permitted outside specify block per IEEE 1800-2023 section 31.8 & 32.7");
            }

            bool is_virt = false;
            bool is_stat = false;
            bool is_ext = false;
            if (match(TokenType::TOKEN_VIRTUAL)) is_virt = true;
            if (match(TokenType::TOKEN_STATIC)) is_stat = true;
            if (match(TokenType::TOKEN_EXTERN)) is_ext = true;
            // Function declaration parsed by parser_function.cpp
            if (match(TokenType::TOKEN_FUNCTION)) {
                auto fn = parse_function();
                if (fn) {
                    if (fn->name.find("::") != std::string::npos) {
                        if (is_virt || is_stat || is_ext || fn->is_static) {
                            throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + fn->name + "'");
                        }
                        bind_out_of_body_function(std::move(fn));
                    } else {
                        fn->is_virtual = is_virt;
                        if (is_stat) fn->is_static = true;
                        mod->functions.push_back(std::move(fn));
                    }
                }
                return true;
            }

            if (match(TokenType::TOKEN_TASK)) {
                auto t = parse_task();
                if (t) {
                    if (t->name.find("::") != std::string::npos) {
                        if (is_virt || is_stat || is_ext || t->is_static) {
                            throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + t->name + "'");
                        }
                        bind_out_of_body_task(std::move(t));
                    } else {
                        t->is_virtual = is_virt;
                        if (is_stat) t->is_static = true;
                        mod->tasks.push_back(std::move(t));
                    }
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_IMPORT) {
                if (peek_token().type == TokenType::TOKEN_STRING) {
                    auto dpi = parse_dpi_import();
                    if (dpi) {
                        std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                        mod->dpi_imports.push_back(sdpi);
                        mod->dpi_import_map[sdpi->sv_name] = sdpi.get();
                    }
                } else {
                    advance(); // consume 'import'
                    while (true) {
                        std::string pkg_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected package name in import");
                        expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after package name in import");
                        if (match(TokenType::TOKEN_STAR)) {
                            if (std::find(mod->wildcard_imports.begin(), mod->wildcard_imports.end(), pkg_name) == mod->wildcard_imports.end()) {
                                mod->wildcard_imports.push_back(pkg_name);
                            }
                        } else {
                            std::string item_name = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected item name or '*' in import");
                            mod->explicit_imports[item_name] = {pkg_name, item_name};
                        }
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after import declaration");
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_EXPORT) {
                auto exp = parse_dpi_export();
                if (exp) {
                    std::shared_ptr<DpiExportNode> sexp = std::move(exp);
                    mod->dpi_exports.push_back(sexp);
                    mod->dpi_export_map[sexp->c_name] = sexp.get();
                    mod->dpi_export_map[sexp->sv_name] = sexp.get();
                    dpi_export_map[sexp->c_name] = sexp;
                    dpi_export_map[sexp->sv_name] = sexp;
                }
                return true;
            }

            if (match(TokenType::TOKEN_INITIAL)) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (match(TokenType::TOKEN_FINAL)) {
                in_final_procedure = true;
                auto proc = std::make_unique<ProcessNode>(ProcessType::FINAL);
                proc->body = parse_statement_or_block();
                in_final_procedure = false;
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (match(TokenType::TOKEN_ALWAYS_COMB)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                proc->is_always_comb = true;
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (match(TokenType::TOKEN_ALWAYS_LATCH)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                proc->is_always_latch = true;
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (match(TokenType::TOKEN_ALWAYS_FF)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = parse_always_ff();
                proc->is_always_ff = true;
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (match(TokenType::TOKEN_ALWAYS)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                if (current.type == TokenType::TOKEN_AT) {
                    advance();
                    if (match(TokenType::TOKEN_STAR)) {
                        auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                        proc->body = parse_statement_or_block();
                        mod->processes.push_back(std::move(proc));
                        return true;
                    }
                    if (match(TokenType::TOKEN_LPAREN)) {
                        if (match(TokenType::TOKEN_STAR)) {
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                            auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                            proc->body = parse_statement_or_block();
                            mod->processes.push_back(std::move(proc));
                            return true;
                        }
                        auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
                        while (true) {
                            EdgeType edge = EdgeType::LEVEL;
                            bool is_edge_kw = false;
                            if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
                            else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;
                            else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "edge") {
                                advance();
                                is_edge_kw = true;
                            }

                            int paren_count = 0;
                            while (match(TokenType::TOKEN_LPAREN)) paren_count++;
                            if (current.type == TokenType::TOKEN_NOT || current.type == TokenType::TOKEN_TILDE ||
                                current.type == TokenType::TOKEN_AND || current.type == TokenType::TOKEN_OR_BIT) {
                                advance();
                            }
                            std::string sig = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected signal name in sensitivity list");
                            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                                if (match(TokenType::TOKEN_DOT)) {
                                    sig += "." + current.text;
                                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sensitivity list");
                                } else if (match(TokenType::TOKEN_LBRACKET)) {
                                    sig += "[" + current.text;
                                    advance();
                                    while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) {
                                        sig += current.text;
                                        advance();
                                    }
                                    if (match(TokenType::TOKEN_RBRACKET)) sig += "]";
                                }
                            }
                            while (paren_count > 0 && match(TokenType::TOKEN_RPAREN)) paren_count--;
                            if (match(TokenType::TOKEN_IFF)) {
                                parse_expression();
                            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff") {
                                advance();
                                parse_expression();
                            }
                            if (is_edge_kw) {
                                proc->sensitivity_list.push_back({EdgeType::POSEDGE, sig});
                                proc->sensitivity_list.push_back({EdgeType::NEGEDGE, sig});
                            } else {
                                proc->sensitivity_list.push_back({edge, sig});
                            }

                            if (match(TokenType::TOKEN_OR) || match(TokenType::TOKEN_GATE_OR) || match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                        proc->body = parse_statement_or_block();
                        mod->processes.push_back(std::move(proc));
                    } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
                        auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
                        std::string sig = current.text;
                        advance();
                        while (match(TokenType::TOKEN_DOT)) {
                            sig += "." + current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sensitivity list");
                        }
                        proc->sensitivity_list.push_back({EdgeType::LEVEL, sig});
                        proc->body = parse_statement_or_block();
                        mod->processes.push_back(std::move(proc));
                    }
                } else {
                    auto proc = std::make_unique<ProcessNode>(ProcessType::ALWAYS);
                    proc->body = parse_statement_or_block();
                    mod->processes.push_back(std::move(proc));
                }
                return true;
            }

            if (match(TokenType::TOKEN_SEMICOLON)) return true;

            if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
                current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO ||
                (current.type == TokenType::TOKEN_IDENTIFIER && current.text.size() > 1 && current.text[0] == '$')) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                proc->body.push_back(parse_statement());
                mod->processes.push_back(std::move(proc));
                return true;
            }

            if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
                auto asrt = parse_assert_property("");
                if (asrt) {
                    mod->assertions.push_back(std::move(asrt));
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                std::string label = current.text;
                advance(); // ident
                advance(); // colon
                if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
                    auto asrt = parse_assert_property(label);
                    if (asrt) {
                        mod->assertions.push_back(std::move(asrt));
                    }
                    return true;
                }
            }

            if (current.type == TokenType::TOKEN_CLOCKING || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "clocking")) {
                advance();
                if (current.type == TokenType::TOKEN_DEFAULT) advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                while (current.type != TokenType::TOKEN_ENDCLOCKING && current.type != TokenType::TOKEN_EOF) advance();
                if (match(TokenType::TOKEN_ENDCLOCKING)) {}
                return true;
            }

            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                std::string mtype = current.text;
                advance();

                std::vector<ParamOverride> param_overrides;
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in parameter override list");
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string pname = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter name after '.'");
                            if (match(TokenType::TOKEN_LPAREN)) {
                                std::unique_ptr<ExpressionNode> pval = nullptr;
                                if (current.type != TokenType::TOKEN_RPAREN) {
                                    bool is_type_override = (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
                                                             current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_INTEGER ||
                                                             current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION ||
                                                             (current.type == TokenType::TOKEN_IDENTIFIER && 
                                                              (current.text == "int" || current.text == "byte" || current.text == "shortint" || 
                                                               current.text == "longint" || current.text == "string" || current.text == "real" || 
                                                               current.text == "shortreal" || current.text == "type")));
                                    if (is_type_override) {
                                        std::string type_str = "";
                                        int pdepth = 0;
                                        int bdepth = 0;
                                        int cdepth = 0;
                                        while (current.type != TokenType::TOKEN_EOF) {
                                            if (pdepth == 0 && bdepth == 0 && cdepth == 0 && current.type == TokenType::TOKEN_RPAREN) {
                                                break;
                                            }
                                            if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                                            else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                                            else if (current.type == TokenType::TOKEN_LBRACKET) bdepth++;
                                            else if (current.type == TokenType::TOKEN_RBRACKET) bdepth--;
                                            else if (current.type == TokenType::TOKEN_LBRACE) cdepth++;
                                            else if (current.type == TokenType::TOKEN_RBRACE) cdepth--;

                                            if (!type_str.empty() && type_str.back() != ':' && type_str.back() != '[' && type_str.back() != '(' &&
                                                current.text != "::" && current.text != "[" && current.text != "]" && current.text != ")") {
                                                type_str += " ";
                                            }
                                            type_str += current.text;
                                            advance();
                                        }
                                        pval = std::make_unique<IdentifierNode>(type_str);
                                    } else {
                                        pval = parse_expression();
                                    }
                                }
                                expect(TokenType::TOKEN_RPAREN, "Expected ')' in named parameter override");
                                param_overrides.push_back({pname, std::move(pval)});
                            } else {
                                param_overrides.push_back({pname, std::make_unique<IdentifierNode>(pname)});
                            }
                        } else {
                            param_overrides.push_back({"", parse_expression()});
                        }
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parameter override list");
                }

                while (true) {
                    static uint64_t anon_gate_cnt = 0;
                    std::string iname;
                    if (current.type == TokenType::TOKEN_LPAREN) {
                        iname = "__cas_anon_inst_" + std::to_string(anon_gate_cnt++);
                    } else {
                        iname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected instance identifier");
                    }
                    bool is_instance_array = false;
                    int64_t arr_msb = 0, arr_lsb = 0;
                    std::vector<std::pair<int64_t, int64_t>> inst_dims;
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        is_instance_array = true;
                        int64_t d_msb = 0, d_lsb = 0;
                        auto r_msb = parse_expression();
                        if (auto num = dynamic_cast<NumberNode*>(r_msb.get())) d_msb = num->aval;
                        else {
                            try {
                                d_msb = (int64_t)eval_const_expr(r_msb.get());
                            } catch (...) {}
                        }
                        if (match(TokenType::TOKEN_COLON)) {
                            auto r_lsb = parse_expression();
                            if (auto num = dynamic_cast<NumberNode*>(r_lsb.get())) d_lsb = num->aval;
                            else {
                                try {
                                    d_lsb = (int64_t)eval_const_expr(r_lsb.get());
                                } catch (...) {}
                            }
                        } else {
                            d_lsb = 0;
                            d_msb = d_msb > 0 ? (d_msb - 1) : 0;
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in instance range");
                        inst_dims.push_back({d_msb, d_lsb});
                        arr_msb = d_msb;
                        arr_lsb = d_lsb;
                    }
                    if (match(TokenType::TOKEN_SEMICOLON)) {
                        if (is_instance_array) {
                            std::function<void(size_t, const std::string&)> expand_dims = [&](size_t d_idx, const std::string& prefix) {
                                if (d_idx == inst_dims.size()) {
                                    auto inst = std::make_unique<InstantiationNode>(mtype, prefix, false);
                                    for (const auto& po : param_overrides) {
                                        inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                                    }
                                    mod->instantiations.push_back(std::move(inst));
                                    return;
                                }
                                int64_t low = std::min(inst_dims[d_idx].first, inst_dims[d_idx].second);
                                int64_t high = std::max(inst_dims[d_idx].first, inst_dims[d_idx].second);
                                for (int64_t idx = low; idx <= high; ++idx) {
                                    expand_dims(d_idx + 1, prefix + "[" + std::to_string(idx) + "]");
                                }
                            };
                            expand_dims(0, iname);
                        } else {
                            auto inst = std::make_unique<InstantiationNode>(mtype, iname, false);
                            for (const auto& po : param_overrides) {
                                inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                            }
                            mod->instantiations.push_back(std::move(inst));
                        }
                        break;
                    }
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in instance port connections");

                    bool positional = false;
                    std::vector<PortConnection> conns;
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        if (match(TokenType::TOKEN_COMMA)) {
                            positional = true;
                            conns.push_back({"", nullptr});
                            continue;
                        }
                        if (match(TokenType::TOKEN_DOT)) {
                            if (match(TokenType::TOKEN_STAR)) {
                                conns.push_back({"*", nullptr});
                            } else {
                                std::string port_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected port name after '.'");
                                if (match(TokenType::TOKEN_LPAREN)) {
                                    std::unique_ptr<ExpressionNode> expr = nullptr;
                                    if (current.type != TokenType::TOKEN_RPAREN) {
                                        expr = parse_expression();
                                    }
                                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing port connection");
                                    conns.push_back({port_name, std::move(expr)});
                                } else {
                                    PortConnection pc;
                                    pc.port_name = port_name;
                                    pc.expr = std::make_unique<IdentifierNode>(port_name);
                                    pc.is_implicit_name_only = true;
                                    conns.push_back(std::move(pc));
                                }
                            }
                        } else {
                            positional = true;
                            auto expr = parse_expression();
                            conns.push_back({"", std::move(expr)});
                        }
                        if (match(TokenType::TOKEN_COMMA)) {
                            if (current.type == TokenType::TOKEN_COMMA) {
                                positional = true;
                                conns.push_back({"", nullptr});
                                advance();
                            }
                            continue;
                        }
                        break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing instance port connections");

                    if (is_prog) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: module, interface, or program instantiation '" + iname + "' is illegal in program scope per IEEE 1800-2023 section 24.3");
                    }

                    if (is_instance_array) {
                        if (inst_dims.size() == 1) {
                            int64_t low = std::min(inst_dims[0].first, inst_dims[0].second);
                            int64_t high = std::max(inst_dims[0].first, inst_dims[0].second);
                            int64_t count = high - low + 1;
                            for (int64_t idx = low; idx <= high; ++idx) {
                                std::string elem_name = iname + "[" + std::to_string(idx) + "]";
                                auto inst = std::make_unique<InstantiationNode>(mtype, elem_name, positional);
                                inst->is_array_instance = true;
                                inst->array_index = idx - low;
                                inst->array_count = count;
                                for (const auto& po : param_overrides) {
                                    inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                                }
                                for (const auto& pc : conns) {
                                    inst->connections.push_back({pc.port_name, pc.expr ? pc.expr->clone() : nullptr, pc.is_implicit_name_only});
                                }
                                mod->instantiations.push_back(std::move(inst));
                            }
                        } else {
                            std::function<void(size_t, const std::string&)> expand_dims = [&](size_t d_idx, const std::string& prefix) {
                                if (d_idx == inst_dims.size()) {
                                    auto inst = std::make_unique<InstantiationNode>(mtype, prefix, positional);
                                    for (const auto& po : param_overrides) {
                                        inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                                    }
                                    for (const auto& pc : conns) {
                                        inst->connections.push_back({pc.port_name, pc.expr ? pc.expr->clone() : nullptr, pc.is_implicit_name_only});
                                    }
                                    mod->instantiations.push_back(std::move(inst));
                                    return;
                                }
                                int64_t low = std::min(inst_dims[d_idx].first, inst_dims[d_idx].second);
                                int64_t high = std::max(inst_dims[d_idx].first, inst_dims[d_idx].second);
                                for (int64_t idx = low; idx <= high; ++idx) {
                                    expand_dims(d_idx + 1, prefix + "[" + std::to_string(idx) + "]");
                                }
                            };
                            expand_dims(0, iname);
                        }
                    } else {
                        auto inst = std::make_unique<InstantiationNode>(mtype, iname, positional);
                        for (const auto& po : param_overrides) {
                            inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                        }
                        inst->connections = std::move(conns);
                        mod->instantiations.push_back(std::move(inst));
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after instance");
                    break;
                }
                return true;
            }
    return false;
}
