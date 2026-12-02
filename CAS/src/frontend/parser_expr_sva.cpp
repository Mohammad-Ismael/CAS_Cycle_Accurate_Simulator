#include "../../include/frontend/parser.hpp"
#include <stdexcept>

std::vector<std::unique_ptr<ExpressionNode>> Parser::parse_inline_constraint_block() {
    std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
    expect(TokenType::TOKEN_LBRACE, "Expected '{' after 'with'");

    std::function<void(std::vector<std::unique_ptr<ExpressionNode>>&)> parse_item =
        [&](std::vector<std::unique_ptr<ExpressionNode>>& out_exprs) {
            if (match(TokenType::TOKEN_SEMICOLON)) return;
            if (match(TokenType::TOKEN_SOFT)) {}
            if (match(TokenType::TOKEN_UNIQUE)) {
                expect(TokenType::TOKEN_LBRACE, "Expected '{' after 'unique'");
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    parse_expression();
                    if (match(TokenType::TOKEN_COMMA)) continue;
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing unique constraint list");
                match(TokenType::TOKEN_SEMICOLON);
                return;
            }
            if (match(TokenType::TOKEN_FOREACH)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'foreach' in constraint");
                while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing foreach in constraint");
                if (match(TokenType::TOKEN_LBRACE)) {
                    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                        parse_item(out_exprs);
                    }
                    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing foreach constraint block");
                } else {
                    parse_item(out_exprs);
                }
                return;
            }
            if (current.type == TokenType::TOKEN_IF) {
                advance(); // consume 'if'
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if' in constraint");
                auto cond = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after condition in constraint");
                std::vector<std::unique_ptr<ExpressionNode>> then_exprs;
                if (match(TokenType::TOKEN_LBRACE)) {
                    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                        parse_item(then_exprs);
                    }
                    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing constraint if-block");
                } else {
                    parse_item(then_exprs);
                }
                std::vector<std::unique_ptr<ExpressionNode>> else_exprs;
                if (match(TokenType::TOKEN_ELSE)) {
                    if (match(TokenType::TOKEN_LBRACE)) {
                        while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                            parse_item(else_exprs);
                        }
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing constraint else-block");
                    } else {
                        parse_item(else_exprs);
                    }
                }
                for (auto& t : then_exprs) {
                    auto true_node = std::make_unique<NumberNode>(1, 1, 0);
                    auto tern = std::make_unique<TernaryOpNode>(cond ? cond->clone() : nullptr, std::move(t), std::move(true_node));
                    out_exprs.push_back(std::move(tern));
                }
                for (auto& e : else_exprs) {
                    auto true_node = std::make_unique<NumberNode>(1, 1, 0);
                    auto tern = std::make_unique<TernaryOpNode>(cond ? cond->clone() : nullptr, std::move(true_node), std::move(e));
                    out_exprs.push_back(std::move(tern));
                }
                return;
            }
            auto expr = parse_expression();
            if (match(TokenType::TOKEN_TRIGGER)) {
                if (match(TokenType::TOKEN_LBRACE)) {
                    std::vector<std::unique_ptr<ExpressionNode>> imp_exprs;
                    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                        parse_item(imp_exprs);
                    }
                    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing implication block");
                    for (auto& ie : imp_exprs) {
                        auto true_node = std::make_unique<NumberNode>(1, 1, 0);
                        auto tern = std::make_unique<TernaryOpNode>(expr ? expr->clone() : nullptr, std::move(ie), std::move(true_node));
                        out_exprs.push_back(std::move(tern));
                    }
                    return;
                } else {
                    std::vector<std::unique_ptr<ExpressionNode>> imp_exprs;
                    parse_item(imp_exprs);
                    for (auto& ie : imp_exprs) {
                        auto true_node = std::make_unique<NumberNode>(1, 1, 0);
                        auto tern = std::make_unique<TernaryOpNode>(expr ? expr->clone() : nullptr, std::move(ie), std::move(true_node));
                        out_exprs.push_back(std::move(tern));
                    }
                    return;
                }
            }
            if (match(TokenType::TOKEN_DIST)) {
                expect(TokenType::TOKEN_LBRACE, "Expected '{' after 'dist'");
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        parse_expression();
                        expect(TokenType::TOKEN_COLON, "Expected ':' in dist range");
                        parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dist range");
                    } else {
                        parse_expression();
                    }
                    if (match(TokenType::TOKEN_COLON_EQ) || match(TokenType::TOKEN_COLON_DIV)) {
                        parse_expression();
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' after dist list");
            }
            if (expr) {
                out_exprs.push_back(std::move(expr));
            }
            match(TokenType::TOKEN_SEMICOLON);
        };

    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
        parse_item(inline_constraints);
    }
    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing inline constraint block");
    return inline_constraints;
}

std::unique_ptr<ExpressionNode> Parser::parse_sequence_element() {
    if (match(TokenType::TOKEN_AT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
        if (match(TokenType::TOKEN_POSEDGE)) {}
        else if (match(TokenType::TOKEN_NEGEDGE)) {}
        std::string clk = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected clock identifier");
        while (match(TokenType::TOKEN_DOT)) {
            clk += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in clock");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing clock");
    }
    if (current.type == TokenType::TOKEN_ALWAYS ||
        (current.type == TokenType::TOKEN_IDENTIFIER &&
         (current.text == "s_always" || current.text == "eventually" || current.text == "s_eventually"))) {
        advance();
        if (match(TokenType::TOKEN_LBRACKET)) {
            parse_expression();
            if (match(TokenType::TOKEN_COLON)) {
                if (match(TokenType::TOKEN_DOLLAR)) {}
                else parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing temporal operator range");
        }
        return parse_sequence_expression();
    }
    auto expr = parse_expression();
    if (current.type == TokenType::TOKEN_REP_CONSEC ||
        current.type == TokenType::TOKEN_REP_NON_CONSEC ||
        current.type == TokenType::TOKEN_REP_GOTO) {
        TokenType rep_tok = current.type;
        std::string rep_text = current.text;
        advance();
        RepetitionType rtype = RepetitionType::CONSECUTIVE;
        if (rep_tok == TokenType::TOKEN_REP_NON_CONSEC) rtype = RepetitionType::NON_CONSECUTIVE;
        else if (rep_tok == TokenType::TOKEN_REP_GOTO) rtype = RepetitionType::GOTO;

        uint32_t min_count = 1;
        uint32_t max_count = 1;
        if (current.type == TokenType::TOKEN_RBRACKET) {
            min_count = (rep_text == "[+") ? 1 : 0;
            max_count = UINT32_MAX;
            advance();
        } else if (match(TokenType::TOKEN_PLUS)) {
            min_count = 1;
            max_count = UINT32_MAX;
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' after '+' repetition");
        } else {
            auto cnt_expr = parse_expression();
            if (auto num = dynamic_cast<NumberNode*>(cnt_expr.get())) {
                min_count = static_cast<uint32_t>(num->aval);
                max_count = min_count;
            }
            if (match(TokenType::TOKEN_COLON)) {
                if (match(TokenType::TOKEN_DOLLAR)) {
                    max_count = UINT32_MAX;
                } else {
                    auto max_expr = parse_expression();
                    if (auto num2 = dynamic_cast<NumberNode*>(max_expr.get())) {
                        max_count = static_cast<uint32_t>(num2->aval);
                    }
                }
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing repetition operator");
        }
        return std::make_unique<SequenceRepetitionNode>(std::move(expr), rtype, min_count, max_count);
    }
    return expr;
}

static bool is_sequence_binary_op(const Token& tok) {
    if (tok.type == TokenType::TOKEN_GATE_AND || tok.type == TokenType::TOKEN_GATE_OR) return true;
    if (tok.type == TokenType::TOKEN_IDENTIFIER) {
        if (tok.text == "and" || tok.text == "or" || tok.text == "intersect" ||
            tok.text == "throughout" || tok.text == "within") {
            return true;
        }
    }
    return false;
}

static SequenceBinaryOp get_sequence_binary_op(const Token& tok) {
    if (tok.type == TokenType::TOKEN_GATE_AND || tok.text == "and") return SequenceBinaryOp::AND;
    if (tok.type == TokenType::TOKEN_GATE_OR || tok.text == "or") return SequenceBinaryOp::OR;
    if (tok.text == "intersect") return SequenceBinaryOp::INTERSECT;
    if (tok.text == "throughout") return SequenceBinaryOp::THROUGHOUT;
    if (tok.text == "within") return SequenceBinaryOp::WITHIN;
    return SequenceBinaryOp::AND;
}

std::unique_ptr<ExpressionNode> Parser::parse_sequence_expression() {
    auto parse_delay_and_clock = [this](uint32_t& delay, uint32_t& max_delay, bool& is_range, std::string& step_clk, EdgeType& step_edge) {
        delay = 1;
        max_delay = 1;
        is_range = false;
        step_clk = "";
        step_edge = EdgeType::POSEDGE;

        if (current.type == TokenType::TOKEN_CYCLE_DELAY) {
            advance();
        } else {
            advance(); advance();
        }

        if (match(TokenType::TOKEN_LBRACKET)) {
            is_range = true;
            if (match(TokenType::TOKEN_STAR)) {
                delay = 0;
                max_delay = UINT32_MAX;
            } else if (match(TokenType::TOKEN_PLUS)) {
                delay = 1;
                max_delay = UINT32_MAX;
            } else {
                auto min_expr = parse_expression();
                if (auto num = dynamic_cast<NumberNode*>(min_expr.get())) {
                    delay = static_cast<uint32_t>(num->aval);
                    max_delay = delay;
                }
                if (match(TokenType::TOKEN_COLON)) {
                    if (match(TokenType::TOKEN_DOLLAR)) {
                        max_delay = UINT32_MAX;
                    } else {
                        auto max_e = parse_expression();
                        if (auto num2 = dynamic_cast<NumberNode*>(max_e.get())) {
                            max_delay = static_cast<uint32_t>(num2->aval);
                        }
                    }
                }
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in cycle delay range");
        } else if (current.type == TokenType::TOKEN_NUMBER) {
            delay = static_cast<uint32_t>(current.num_val);
            max_delay = delay;
            advance();
        }

        if (match(TokenType::TOKEN_AT)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
            if (match(TokenType::TOKEN_POSEDGE)) step_edge = EdgeType::POSEDGE;
            else if (match(TokenType::TOKEN_NEGEDGE)) step_edge = EdgeType::NEGEDGE;
            else step_edge = EdgeType::LEVEL;
            step_clk = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected clock identifier");
            while (match(TokenType::TOKEN_DOT)) {
                step_clk += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in clock");
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing clock");
        }
    };

    std::unique_ptr<ExpressionNode> seq_res;

    if (current.type == TokenType::TOKEN_CYCLE_DELAY ||
        (current.type == TokenType::TOKEN_HASH && peek_token().type == TokenType::TOKEN_HASH)) {
        std::vector<SequenceConcatItem> items;
        while (current.type == TokenType::TOKEN_CYCLE_DELAY ||
               (current.type == TokenType::TOKEN_HASH && peek_token().type == TokenType::TOKEN_HASH)) {
            uint32_t delay = 1, max_delay = 1;
            bool is_range = false;
            std::string step_clk = "";
            EdgeType step_edge = EdgeType::POSEDGE;
            parse_delay_and_clock(delay, max_delay, is_range, step_clk, step_edge);

            auto next_elem = parse_sequence_element();
            items.push_back({delay, max_delay, is_range, step_clk, step_edge, std::move(next_elem)});
        }
        seq_res = std::make_unique<SequenceConcatNode>(std::move(items));
    } else {
        auto first = parse_sequence_element();

        if (current.type == TokenType::TOKEN_CYCLE_DELAY ||
            (current.type == TokenType::TOKEN_HASH && peek_token().type == TokenType::TOKEN_HASH)) {
            std::vector<SequenceConcatItem> items;
            items.push_back({0, 0, false, "", EdgeType::POSEDGE, std::move(first)});

            while (current.type == TokenType::TOKEN_CYCLE_DELAY ||
                   (current.type == TokenType::TOKEN_HASH && peek_token().type == TokenType::TOKEN_HASH)) {
                uint32_t delay = 1, max_delay = 1;
                bool is_range = false;
                std::string step_clk = "";
                EdgeType step_edge = EdgeType::POSEDGE;
                parse_delay_and_clock(delay, max_delay, is_range, step_clk, step_edge);

                auto next_elem = parse_sequence_element();
                items.push_back({delay, max_delay, is_range, step_clk, step_edge, std::move(next_elem)});
            }
            seq_res = std::make_unique<SequenceConcatNode>(std::move(items));
        } else {
            seq_res = std::move(first);
        }
    }

    while (is_sequence_binary_op(current)) {
        SequenceBinaryOp op = get_sequence_binary_op(current);
        advance();
        auto rhs = parse_sequence_expression();
        seq_res = std::make_unique<SequenceBinaryOpNode>(op, std::move(seq_res), std::move(rhs));
    }


    return seq_res;
}

const LetDeclNode* Parser::find_visible_let(const std::string& name) const {
    auto colon = name.find("::");
    if (colon != std::string::npos) {
        std::string pkg_name = name.substr(0, colon);
        std::string item_name = name.substr(colon + 2);
        auto pit = global_packages.find(pkg_name);
        if (pit != global_packages.end()) {
            auto lit = pit->second->let_decl_map.find(item_name);
            if (lit != pit->second->let_decl_map.end()) return lit->second.get();
        }
        auto git = global_let_decls.find(name);
        if (git != global_let_decls.end()) return git->second.get();
        return nullptr;
    }

    if (current_parsing_module) {
        auto it = current_parsing_module->let_decl_map.find(name);
        if (it != current_parsing_module->let_decl_map.end()) return it->second.get();

        auto eit = current_parsing_module->explicit_imports.find(name);
        if (eit != current_parsing_module->explicit_imports.end()) {
            auto pit = global_packages.find(eit->second.first);
            if (pit != global_packages.end()) {
                auto lit = pit->second->let_decl_map.find(eit->second.second);
                if (lit != pit->second->let_decl_map.end()) return lit->second.get();
            }
        }

        for (const auto& pkg_name : current_parsing_module->wildcard_imports) {
            auto pit = global_packages.find(pkg_name);
            if (pit != global_packages.end()) {
                auto lit = pit->second->let_decl_map.find(name);
                if (lit != pit->second->let_decl_map.end()) return lit->second.get();
            }
        }
    }

    if (current_parsing_package) {
        auto it = current_parsing_package->let_decl_map.find(name);
        if (it != current_parsing_package->let_decl_map.end()) return it->second.get();

        for (const auto& pkg_name : current_parsing_package->wildcard_imports) {
            auto pit = global_packages.find(pkg_name);
            if (pit != global_packages.end()) {
                auto lit = pit->second->let_decl_map.find(name);
                if (lit != pit->second->let_decl_map.end()) return lit->second.get();
            }
        }
    }

    for (const auto& pkg_name : global_wildcard_imports) {
        auto pit = global_packages.find(pkg_name);
        if (pit != global_packages.end()) {
            auto lit = pit->second->let_decl_map.find(name);
            if (lit != pit->second->let_decl_map.end()) return lit->second.get();
        }
    }

    auto git = global_let_decls.find(name);
    if (git != global_let_decls.end()) return git->second.get();

    return nullptr;
}

std::unique_ptr<ExpressionNode> Parser::expand_let(
    const LetDeclNode* let_decl,
    std::vector<std::unique_ptr<ExpressionNode>> actual_args,
    const std::vector<std::string>& arg_names)
{
    if (!let_decl) return nullptr;

    if (active_let_expansions.count(let_decl->name)) {
        throw std::runtime_error("[CAS-DTINPCIL] Recursive let declaration or invocation is illegal per IEEE 1800-2023 section 11.12: '" + let_decl->name + "'");
    }
    active_let_expansions.insert(let_decl->name);
    struct ExpansionGuard {
        std::unordered_set<std::string>& s;
        std::string k;
        ~ExpansionGuard() { s.erase(k); }
    } guard{active_let_expansions, let_decl->name};

    std::unordered_map<std::string, std::unique_ptr<ExpressionNode>> bound_args;
    bool has_named = false;
    for (const auto& nm : arg_names) {
        if (!nm.empty()) { has_named = true; break; }
    }

    if (!has_named) {
        if (actual_args.size() > let_decl->ports.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Too many arguments passed to let '" + let_decl->name + "' per IEEE 1800-2023 section 11.12");
        }
        for (size_t i = 0; i < let_decl->ports.size(); ++i) {
            const auto& port = let_decl->ports[i];
            if (i < actual_args.size() && actual_args[i] != nullptr) {
                bound_args[port.name] = std::move(actual_args[i]);
            } else if (port.default_value != nullptr) {
                bound_args[port.name] = port.default_value->clone();
            } else {
                throw std::runtime_error("[CAS-DTINPCIL] Missing required argument '" + port.name + "' in call to let '" + let_decl->name + "' per IEEE 1800-2023 section 11.12");
            }
        }
    } else {
        std::unordered_map<std::string, std::unique_ptr<ExpressionNode>> passed_named;
        for (size_t i = 0; i < actual_args.size(); ++i) {
            std::string nm = (i < arg_names.size()) ? arg_names[i] : "";
            if (!nm.empty() && nm[0] == '.') nm = nm.substr(1);
            if (nm.empty() && i < let_decl->ports.size()) {
                nm = let_decl->ports[i].name;
            }
            passed_named[nm] = std::move(actual_args[i]);
        }
        for (const auto& port : let_decl->ports) {
            auto pit = passed_named.find(port.name);
            if (pit != passed_named.end() && pit->second != nullptr) {
                bound_args[port.name] = std::move(pit->second);
            } else if (port.default_value != nullptr) {
                bound_args[port.name] = port.default_value->clone();
            } else {
                throw std::runtime_error("[CAS-DTINPCIL] Missing required argument '" + port.name + "' in call to let '" + let_decl->name + "' per IEEE 1800-2023 section 11.12");
            }
        }
    }

    // Apply type casting for typed formals
    for (const auto& port : let_decl->ports) {
        if (port.is_typed) {
            auto& arg_expr = bound_args[port.name];
            arg_expr = std::make_unique<CastNode>(port.data_type, std::move(arg_expr), port.width, port.is_signed);
        }
    }

    // Build raw pointer map for substitute
    std::unordered_map<std::string, const ExpressionNode*> subst_map;
    for (const auto& kv : bound_args) {
        subst_map[kv.first] = kv.second.get();
    }

    return substitute_let_in_expr(let_decl->body_expr.get(), subst_map);
}

std::unique_ptr<ExpressionNode> Parser::substitute_let_in_expr(
    const ExpressionNode* expr,
    const std::unordered_map<std::string, const ExpressionNode*>& subst)
{
    if (!expr) return nullptr;

    if (auto id = dynamic_cast<const IdentifierNode*>(expr)) {
        auto it = subst.find(id->name);
        if (it != subst.end() && it->second != nullptr) {
            return it->second->clone();
        }
        return id->clone();
    }

    if (auto bo = dynamic_cast<const BinaryOpNode*>(expr)) {
        return std::make_unique<BinaryOpNode>(
            bo->op,
            substitute_let_in_expr(bo->lhs.get(), subst),
            substitute_let_in_expr(bo->rhs.get(), subst)
        );
    }

    if (auto uo = dynamic_cast<const UnaryOpNode*>(expr)) {
        return std::make_unique<UnaryOpNode>(
            uo->op,
            substitute_let_in_expr(uo->operand.get(), subst)
        );
    }

    if (auto to = dynamic_cast<const TernaryOpNode*>(expr)) {
        return std::make_unique<TernaryOpNode>(
            substitute_let_in_expr(to->condition.get(), subst),
            substitute_let_in_expr(to->true_expr.get(), subst),
            substitute_let_in_expr(to->false_expr.get(), subst)
        );
    }

    if (auto co = dynamic_cast<const ConcatNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> elems;
        for (const auto& el : co->elements) {
            elems.push_back(substitute_let_in_expr(el.get(), subst));
        }
        return std::make_unique<ConcatNode>(std::move(elems));
    }

    if (auto uco = dynamic_cast<const UnpackedConcatNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> elems;
        for (const auto& el : uco->elements) {
            elems.push_back(substitute_let_in_expr(el.get(), subst));
        }
        return std::make_unique<UnpackedConcatNode>(std::move(elems), uco->is_pattern);
    }

    if (auto sco = dynamic_cast<const StreamingConcatNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> items;
        for (const auto& item : sco->stream_items) {
            items.push_back(substitute_let_in_expr(item.get(), subst));
        }
        return std::make_unique<StreamingConcatNode>(
            sco->direction,
            substitute_let_in_expr(sco->slice_size.get(), subst),
            std::move(items)
        );
    }

    if (auto ro = dynamic_cast<const ReplicateNode*>(expr)) {
        return std::make_unique<ReplicateNode>(
            substitute_let_in_expr(ro->count_expr.get(), subst),
            substitute_let_in_expr(ro->target_expr.get(), subst)
        );
    }

    if (auto iso = dynamic_cast<const IndexSelectNode*>(expr)) {
        std::string base_name = iso->name;
        auto it = subst.find(base_name);
        if (it != subst.end() && it->second != nullptr) {
            if (auto aid = dynamic_cast<const IdentifierNode*>(it->second)) {
                base_name = aid->name;
            } else if (auto acid = dynamic_cast<const CastNode*>(it->second)) {
                if (auto cid = dynamic_cast<const IdentifierNode*>(acid->expr.get())) {
                    base_name = cid->name;
                }
            } else if (auto ascid = dynamic_cast<const StaticCastExprNode*>(it->second)) {
                if (auto cid = dynamic_cast<const IdentifierNode*>(ascid->expr.get())) {
                    base_name = cid->name;
                }
            }
        }
        std::unique_ptr<IndexSelectNode> res;
        if (!iso->is_part_select) {
            res = std::make_unique<IndexSelectNode>(
                base_name,
                substitute_let_in_expr(iso->msb_expr.get(), subst)
            );
        } else {
            res = std::make_unique<IndexSelectNode>(
                base_name,
                substitute_let_in_expr(iso->msb_expr.get(), subst),
                substitute_let_in_expr(iso->lsb_expr.get(), subst)
            );
        }
        res->has_bit_select = iso->has_bit_select;
        res->bit_msb_expr = substitute_let_in_expr(iso->bit_msb_expr.get(), subst);
        res->bit_lsb_expr = substitute_let_in_expr(iso->bit_lsb_expr.get(), subst);
        return res;
    }

    if (auto co = dynamic_cast<const CastNode*>(expr)) {
        return std::make_unique<CastNode>(
            co->target_type,
            substitute_let_in_expr(co->expr.get(), subst),
            co->width,
            co->is_signed
        );
    }

    if (auto sco = dynamic_cast<const StaticCastExprNode*>(expr)) {
        return std::make_unique<StaticCastExprNode>(
            sco->kind,
            sco->target_width,
            sco->target_type_name,
            substitute_let_in_expr(sco->expr.get(), subst)
        );
    }

    if (auto fco = dynamic_cast<const FunctionCallNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> c_args;
        for (const auto& a : fco->args) {
            c_args.push_back(substitute_let_in_expr(a.get(), subst));
        }
        const LetDeclNode* inner_let = find_visible_let(fco->func_name);
        if (inner_let) {
            return expand_let(inner_let, std::move(c_args), fco->arg_names);
        }
        return std::make_unique<FunctionCallNode>(fco->func_name, std::move(c_args), fco->arg_names);
    }

    if (auto mco = dynamic_cast<const MethodCallNode*>(expr)) {
        std::string vname = mco->var_name;
        auto it = subst.find(vname);
        if (it != subst.end() && it->second != nullptr) {
            if (auto aid = dynamic_cast<const IdentifierNode*>(it->second)) {
                vname = aid->name;
            }
        }
        std::vector<std::unique_ptr<ExpressionNode>> c_args;
        for (const auto& a : mco->args) {
            c_args.push_back(substitute_let_in_expr(a.get(), subst));
        }
        return std::make_unique<MethodCallNode>(
            vname,
            mco->method_name,
            std::move(c_args),
            substitute_let_in_expr(mco->with_expr.get(), subst),
            mco->arg_names,
            mco->target_expr ? substitute_let_in_expr(mco->target_expr.get(), subst) : nullptr
        );
    }

    if (auto mao = dynamic_cast<const MemberAccessNode*>(expr)) {
        std::string vname = mao->var_name;
        auto it = subst.find(vname);
        if (it != subst.end() && it->second != nullptr) {
            if (auto aid = dynamic_cast<const IdentifierNode*>(it->second)) {
                vname = aid->name;
            }
        }
        return std::make_unique<MemberAccessNode>(vname, mao->member_name);
    }

    return expr->clone();
}
