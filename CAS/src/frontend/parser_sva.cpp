#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::unique_ptr<PropertyNode> Parser::parse_property() {
    expect(TokenType::TOKEN_PROPERTY, "Expected 'property'");
    std::string prop_name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected property name");

    if (match(TokenType::TOKEN_LPAREN)) {
        int depth = 1;
        while (depth > 0 && current.type != TokenType::TOKEN_EOF) {
            if (current.type == TokenType::TOKEN_LPAREN) depth++;
            else if (current.type == TokenType::TOKEN_RPAREN) depth--;
            advance();
        }
    }
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after property header");

    auto prop = std::make_unique<PropertyNode>();
    prop->name = prop_name;

    auto parse_sva_local_decl = [&](std::vector<SvaLocalVar>& local_vars) {
        while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
               current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_BIT ||
               current.type == TokenType::TOKEN_INTEGER ||
               (current.type == TokenType::TOKEN_IDENTIFIER && 
                (current.text == "byte" || current.text == "shortint" || current.text == "int" || current.text == "longint"))) {
            std::string type_name = current.text;
            bool is_int = (current.type == TokenType::TOKEN_INTEGER || current.text == "int");
            advance();
            bool is_signed = is_int;
            if (current.type == TokenType::TOKEN_SIGNED) {
                is_signed = true;
                advance();
            }
            uint32_t width = is_int ? 32 : 1;
            if (type_name == "byte") width = 8;
            else if (type_name == "shortint") width = 16;
            else if (type_name == "longint") width = 64;

            if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb_e = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                auto lsb_e = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                    if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                        width = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                    }
                }
            }

            while (true) {
                std::string vname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier in local variable declaration");
                if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                    parse_expression();
                }
                SvaLocalVar p;
                p.name = vname;
                p.width = width;
                p.is_signed = is_signed;
                local_vars.push_back(p);
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after local variable declaration");
        }
    };

    parse_sva_local_decl(prop->local_vars);

    if (match(TokenType::TOKEN_AT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
        if (match(TokenType::TOKEN_POSEDGE)) {
            prop->clock_edge = EdgeType::POSEDGE;
        } else if (match(TokenType::TOKEN_NEGEDGE)) {
            prop->clock_edge = EdgeType::NEGEDGE;
        } else {
            prop->clock_edge = EdgeType::LEVEL;
        }
        prop->clock_signal = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected clock identifier in property");
        while (match(TokenType::TOKEN_DOT)) {
            prop->clock_signal += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in property clock");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing property clock");
    }

    if (match(TokenType::TOKEN_DISABLE)) {
        expect(TokenType::TOKEN_IFF, "Expected 'iff' after 'disable'");
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'disable iff'");
        prop->disable_expr = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing 'disable iff'");
    }

    auto first_expr = parse_sequence_expression();
    if (match(TokenType::TOKEN_IFF)) {
        auto rhs_expr = parse_sequence_expression();
        first_expr = std::make_unique<BinaryOpNode>("iff", std::move(first_expr), std::move(rhs_expr));
    } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff") {
        advance();
        auto rhs_expr = parse_sequence_expression();
        first_expr = std::make_unique<BinaryOpNode>("iff", std::move(first_expr), std::move(rhs_expr));
    }
    if (match(TokenType::TOKEN_NON_OVERLAP_IMP)) {
        prop->imp_type = ImplicationType::NON_OVERLAPPING;
        prop->antecedent = std::move(first_expr);
        prop->consequent = parse_sequence_expression();
    } else if (match(TokenType::TOKEN_OVERLAP_IMP)) {
        prop->imp_type = ImplicationType::OVERLAPPING;
        prop->antecedent = std::move(first_expr);
        prop->consequent = parse_sequence_expression();
    } else {
        prop->imp_type = ImplicationType::NONE;
        prop->antecedent = std::move(first_expr);
    }
    if (prop->imp_type == ImplicationType::NONE && prop->antecedent) {
        if (auto bin = dynamic_cast<BinaryOpNode*>(prop->antecedent.get())) {
            if (bin->op == "|->" || bin->op == "|=>") {
                prop->imp_type = (bin->op == "|->") ? ImplicationType::OVERLAPPING : ImplicationType::NON_OVERLAPPING;
                prop->consequent = std::move(bin->rhs);
                prop->antecedent = std::move(bin->lhs);
            }
        }
    }
    while (current.type == TokenType::TOKEN_NON_OVERLAP_IMP || current.type == TokenType::TOKEN_OVERLAP_IMP) {
        TokenType op = current.type;
        advance();
        auto next_expr = parse_sequence_expression();
        prop->antecedent = std::make_unique<BinaryOpNode>("&&", std::move(prop->antecedent), std::move(prop->consequent));
        prop->consequent = std::move(next_expr);
        prop->imp_type = (op == TokenType::TOKEN_NON_OVERLAP_IMP) ? ImplicationType::NON_OVERLAPPING : ImplicationType::OVERLAPPING;
    }

    match(TokenType::TOKEN_SEMICOLON);
    expect(TokenType::TOKEN_ENDPROPERTY, "Expected 'endproperty'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
    }
    return prop;
}

std::unique_ptr<SequenceNode> Parser::parse_sequence() {
    expect(TokenType::TOKEN_SEQUENCE, "Expected 'sequence'");
    std::string seq_name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected sequence name");

    if (match(TokenType::TOKEN_LPAREN)) {
        int depth = 1;
        while (depth > 0 && current.type != TokenType::TOKEN_EOF) {
            if (current.type == TokenType::TOKEN_LPAREN) depth++;
            else if (current.type == TokenType::TOKEN_RPAREN) depth--;
            advance();
        }
    }
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after sequence header");

    auto seq = std::make_unique<SequenceNode>();
    seq->name = seq_name;

    while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
           current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_BIT ||
           current.type == TokenType::TOKEN_INTEGER ||
           (current.type == TokenType::TOKEN_IDENTIFIER && 
            (current.text == "byte" || current.text == "shortint" || current.text == "int" || current.text == "longint"))) {
        std::string type_name = current.text;
        bool is_int = (current.type == TokenType::TOKEN_INTEGER || current.text == "int");
        advance();
        bool is_signed = is_int;
        if (current.type == TokenType::TOKEN_SIGNED) {
            is_signed = true;
            advance();
        }
        uint32_t width = is_int ? 32 : 1;
        if (type_name == "byte") width = 8;
        else if (type_name == "shortint") width = 16;
        else if (type_name == "longint") width = 64;

        if (match(TokenType::TOKEN_LBRACKET)) {
            auto msb_e = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in range");
            auto lsb_e = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
            if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                    width = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                }
            }
        }

        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier in local variable declaration");
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                parse_expression();
            }
            SvaLocalVar p;
            p.name = vname;
            p.width = width;
            p.is_signed = is_signed;
            seq->local_vars.push_back(p);
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after local variable declaration");
    }

    if (match(TokenType::TOKEN_AT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
        if (match(TokenType::TOKEN_POSEDGE)) {
            seq->clock_edge = EdgeType::POSEDGE;
        } else if (match(TokenType::TOKEN_NEGEDGE)) {
            seq->clock_edge = EdgeType::NEGEDGE;
        } else {
            seq->clock_edge = EdgeType::LEVEL;
        }
        seq->clock_signal = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected clock identifier in sequence");
        while (match(TokenType::TOKEN_DOT)) {
            seq->clock_signal += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sequence clock");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sequence clock");
    }

    auto seq_expr = parse_sequence_expression();
    if (auto concat = dynamic_cast<SequenceConcatNode*>(seq_expr.get())) {
        for (auto& item : concat->elements) {
            seq->items.push_back({item.delay, item.max_delay, item.is_range, item.clock_signal, item.clock_edge, std::move(item.expr)});
        }
    } else {
        seq->items.push_back({0, 0, false, "", EdgeType::POSEDGE, std::move(seq_expr)});
    }

    match(TokenType::TOKEN_SEMICOLON);
    expect(TokenType::TOKEN_ENDSEQUENCE, "Expected 'endsequence'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
    }
    return seq;
}

std::unique_ptr<AssertPropertyStatementNode> Parser::parse_assert_property(const std::string& label) {
    bool is_assume = (current.type == TokenType::TOKEN_ASSUME);
    bool is_expect = (current.type == TokenType::TOKEN_EXPECT);
    bool is_assert = (current.type == TokenType::TOKEN_ASSERT);
    advance(); // consume assert/assume/expect

    bool is_deferred_zero = false;
    bool is_final = false;
    if (match(TokenType::TOKEN_HASH)) {
        if (current.type == TokenType::TOKEN_NUMBER && current.num_val == 0) {
            advance();
            is_deferred_zero = true;
        }
    } else if (match(TokenType::TOKEN_FINAL)) {
        is_final = true;
    }

    bool is_property = match(TokenType::TOKEN_PROPERTY);
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after assertion");

    auto assert_node = std::make_unique<AssertPropertyStatementNode>();
    assert_node->label = label;
    assert_node->is_assume = is_assume;
    assert_node->is_expect = is_expect;
    assert_node->is_deferred_zero = is_deferred_zero;
    assert_node->is_final = is_final;

    if (is_property && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_RPAREN) {
        assert_node->property_name = current.text;
        advance();
    } else if (is_property && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_DOT) {
        std::string pname = current.text;
        advance(); // ident
        expect(TokenType::TOKEN_DOT, "Expected '.' in property name");
        pname += "." + current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in property name");
        assert_node->property_name = pname;
    } else {
        auto inlined = std::make_unique<PropertyNode>();
        if (is_property || is_expect) {
            while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
                   current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_BIT ||
                   current.type == TokenType::TOKEN_INTEGER ||
                   (current.type == TokenType::TOKEN_IDENTIFIER && 
                    (current.text == "byte" || current.text == "shortint" || current.text == "int" || current.text == "longint"))) {
                std::string type_name = current.text;
                bool is_int = (current.type == TokenType::TOKEN_INTEGER || current.text == "int");
                advance();
                bool is_signed = is_int;
                if (current.type == TokenType::TOKEN_SIGNED) {
                    is_signed = true;
                    advance();
                }
                uint32_t width = is_int ? 32 : 1;
                if (type_name == "byte") width = 8;
                else if (type_name == "shortint") width = 16;
                else if (type_name == "longint") width = 64;

                if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb_e = parse_expression();
                    expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                    auto lsb_e = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                    if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                        if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                            width = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                        }
                    }
                }

                while (true) {
                    std::string vname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier in local variable declaration");
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        parse_expression();
                    }
                    SvaLocalVar p;
                    p.name = vname;
                    p.width = width;
                    p.is_signed = is_signed;
                    inlined->local_vars.push_back(p);
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after local variable declaration");
            }
            if (match(TokenType::TOKEN_AT)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
                if (match(TokenType::TOKEN_POSEDGE)) inlined->clock_edge = EdgeType::POSEDGE;
                else if (match(TokenType::TOKEN_NEGEDGE)) inlined->clock_edge = EdgeType::NEGEDGE;
                inlined->clock_signal = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected clock identifier");
                while (match(TokenType::TOKEN_DOT)) {
                    inlined->clock_signal += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in clock signal");
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing clock");
            }
            if (match(TokenType::TOKEN_DISABLE)) {
                expect(TokenType::TOKEN_IFF, "Expected 'iff'");
                expect(TokenType::TOKEN_LPAREN, "Expected '('");
                inlined->disable_expr = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')'");
            }
        }
        auto first_expr = parse_sequence_expression();
        if (is_property || is_expect) {
            if (match(TokenType::TOKEN_IFF)) {
                auto rhs_expr = parse_sequence_expression();
                first_expr = std::make_unique<BinaryOpNode>("iff", std::move(first_expr), std::move(rhs_expr));
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff") {
                advance();
                auto rhs_expr = parse_sequence_expression();
                first_expr = std::make_unique<BinaryOpNode>("iff", std::move(first_expr), std::move(rhs_expr));
            }
        }
        if ((is_property || is_expect) && match(TokenType::TOKEN_NON_OVERLAP_IMP)) {
            inlined->imp_type = ImplicationType::NON_OVERLAPPING;
            inlined->antecedent = std::move(first_expr);
            inlined->consequent = parse_sequence_expression();
        } else if ((is_property || is_expect) && match(TokenType::TOKEN_OVERLAP_IMP)) {
            inlined->imp_type = ImplicationType::OVERLAPPING;
            inlined->antecedent = std::move(first_expr);
            inlined->consequent = parse_sequence_expression();
        } else {
            inlined->imp_type = ImplicationType::NONE;
            inlined->antecedent = std::move(first_expr);
        }
        if (inlined->imp_type == ImplicationType::NONE && inlined->antecedent) {
            if (auto bin = dynamic_cast<BinaryOpNode*>(inlined->antecedent.get())) {
                if (bin->op == "|->" || bin->op == "|=>") {
                    inlined->imp_type = (bin->op == "|->") ? ImplicationType::OVERLAPPING : ImplicationType::NON_OVERLAPPING;
                    inlined->consequent = std::move(bin->rhs);
                    inlined->antecedent = std::move(bin->lhs);
                }
            }
        }
        while ((is_property || is_expect) && (current.type == TokenType::TOKEN_NON_OVERLAP_IMP || current.type == TokenType::TOKEN_OVERLAP_IMP)) {
            TokenType op = current.type;
            advance();
            auto next_expr = parse_sequence_expression();
            inlined->antecedent = std::make_unique<BinaryOpNode>("&&", std::move(inlined->antecedent), std::move(inlined->consequent));
            inlined->consequent = std::move(next_expr);
            inlined->imp_type = (op == TokenType::TOKEN_NON_OVERLAP_IMP) ? ImplicationType::NON_OVERLAPPING : ImplicationType::OVERLAPPING;
        }
        assert_node->inlined_property = std::move(inlined);
    }
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing assertion");

    if (current.type == TokenType::TOKEN_BEGIN ||
        (current.type != TokenType::TOKEN_ELSE && current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF)) {
        assert_node->pass_statements = parse_statement_or_block();
    }

    if (match(TokenType::TOKEN_ELSE)) {
        assert_node->fail_statements = parse_statement_or_block();
    }

    match(TokenType::TOKEN_SEMICOLON);
    return assert_node;
}

