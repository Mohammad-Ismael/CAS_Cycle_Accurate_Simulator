#include "../../include/frontend/parser.hpp"
#include <stdexcept>

std::unique_ptr<ExpressionNode> Parser::parse_primary() {
    if (match(TokenType::TOKEN_NEW)) {
        if (match(TokenType::TOKEN_LBRACKET)) {
            auto size_expr = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' after size in 'new[]'");
            std::unique_ptr<ExpressionNode> copy_src = nullptr;
            if (match(TokenType::TOKEN_LPAREN)) {
                copy_src = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing copy constructor source");
            }
            return std::make_unique<NewArrayNode>(std::move(size_expr), std::move(copy_src));
        }
        std::vector<std::unique_ptr<ExpressionNode>> args;
        std::vector<std::string> arg_names;
        bool is_shallow = false;
        if (match(TokenType::TOKEN_LPAREN)) {
            auto parsed = parse_call_argument_list();
            args = std::move(parsed.args);
            arg_names = std::move(parsed.arg_names);
        } else if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_THIS) {
            auto src_expr = parse_primary();
            args.push_back(std::move(src_expr));
            is_shallow = true;
        }
        return std::make_unique<ClassNewNode>("", std::move(args), std::move(arg_names), is_shallow);
    }

    if (match(TokenType::TOKEN_NULL)) {
        return std::make_unique<NullNode>();
    }

    if (match(TokenType::TOKEN_TAGGED)) {
        std::string mem_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after 'tagged'");
        std::unique_ptr<ExpressionNode> payload = nullptr;
        if (current.type != TokenType::TOKEN_SEMICOLON &&
            current.type != TokenType::TOKEN_RPAREN &&
            current.type != TokenType::TOKEN_COMMA &&
            current.type != TokenType::TOKEN_RBRACE &&
            current.type != TokenType::TOKEN_RBRACKET &&
            current.type != TokenType::TOKEN_COLON &&
            current.type != TokenType::TOKEN_END) {
            payload = parse_unary();
        }
        return std::make_unique<TaggedUnionExprNode>(mem_name, std::move(payload));
    }

    if (match(TokenType::TOKEN_CAST)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $cast");
        auto dest = parse_expression();
        expect(TokenType::TOKEN_COMMA, "Expected ',' in $cast(dest, src)");
        auto src = parse_expression();
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $cast");
        return std::make_unique<SysCastCallNode>(std::move(dest), std::move(src));
    }

    if (current.type == TokenType::TOKEN_SYS_DIMENSIONS ||
        current.type == TokenType::TOKEN_SYS_UNPACKED_DIMENSIONS) {
        TokenType qtok = current.type;
        std::string fname = current.text;
        advance();
        DimQueryKind kind = (qtok == TokenType::TOKEN_SYS_DIMENSIONS)
                            ? DimQueryKind::TOTAL_DIMENSIONS
                            : DimQueryKind::UNPACKED_DIMENSIONS;
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after " + fname);
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires exactly one argument per IEEE 1800-2023 section 20.7");
        }

        std::string type_name_arg = "";
        std::unique_ptr<ExpressionNode> target = nullptr;

        bool is_prim_keyword = (current.type == TokenType::TOKEN_LOGIC ||
                                current.type == TokenType::TOKEN_REG ||
                                current.type == TokenType::TOKEN_BIT ||
                                current.type == TokenType::TOKEN_INTEGER ||
                                current.type == TokenType::TOKEN_REAL ||
                                current.type == TokenType::TOKEN_SHORTREAL ||
                                current.type == TokenType::TOKEN_CHANDLE ||
                                current.type == TokenType::TOKEN_VOID ||
                                (current.type == TokenType::TOKEN_IDENTIFIER &&
                                 (current.text == "int" || current.text == "byte" ||
                                  current.text == "shortint" || current.text == "longint" ||
                                  current.text == "time" || current.text == "string" ||
                                  current.text == "shortreal" || current.text == "realtime")));

        if (is_prim_keyword) {
            type_name_arg = current.text;
            advance();
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in dimension");
                auto lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' after dimension");
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(msb.get())) m = nm->aval;
                if (auto nl = dynamic_cast<NumberNode*>(lsb.get())) l = nl->aval;
                type_name_arg += "[" + std::to_string(m) + ":" + std::to_string(l) + "]";
            }
        } else {
            target = parse_expression();
        }

        if (current.type == TokenType::TOKEN_COMMA) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires exactly one argument per IEEE 1800-2023 section 20.7");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing " + fname);

        return std::make_unique<ArrayDimensionQueryNode>(kind, std::move(target), type_name_arg);
    }

    if (current.type == TokenType::TOKEN_SYS_LEFT ||
        current.type == TokenType::TOKEN_SYS_RIGHT ||
        current.type == TokenType::TOKEN_SYS_LOW ||
        current.type == TokenType::TOKEN_SYS_HIGH ||
        current.type == TokenType::TOKEN_SYS_INCREMENT) {

        TokenType qtok = current.type;
        std::string fname = current.text;
        advance();
        BoundQueryKind kind;
        if (qtok == TokenType::TOKEN_SYS_LEFT) kind = BoundQueryKind::LEFT;
        else if (qtok == TokenType::TOKEN_SYS_RIGHT) kind = BoundQueryKind::RIGHT;
        else if (qtok == TokenType::TOKEN_SYS_LOW) kind = BoundQueryKind::LOW;
        else if (qtok == TokenType::TOKEN_SYS_HIGH) kind = BoundQueryKind::HIGH;
        else kind = BoundQueryKind::INCREMENT;

        expect(TokenType::TOKEN_LPAREN, "Expected '(' after " + fname);
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires at least one argument per IEEE 1800-2023 section 20.7");
        }

        std::string type_name_arg = "";
        std::unique_ptr<ExpressionNode> target = nullptr;

        bool is_prim_keyword = (current.type == TokenType::TOKEN_LOGIC ||
                                current.type == TokenType::TOKEN_REG ||
                                current.type == TokenType::TOKEN_BIT ||
                                current.type == TokenType::TOKEN_INTEGER ||
                                current.type == TokenType::TOKEN_REAL ||
                                current.type == TokenType::TOKEN_SHORTREAL ||
                                current.type == TokenType::TOKEN_CHANDLE ||
                                current.type == TokenType::TOKEN_VOID ||
                                (current.type == TokenType::TOKEN_IDENTIFIER &&
                                 (current.text == "int" || current.text == "byte" ||
                                  current.text == "shortint" || current.text == "longint" ||
                                  current.text == "time" || current.text == "string" ||
                                  current.text == "shortreal" || current.text == "realtime")));

        if (is_prim_keyword) {
            type_name_arg = current.text;
            advance();
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in dimension");
                auto lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' after dimension");
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(msb.get())) m = nm->aval;
                if (auto nl = dynamic_cast<NumberNode*>(lsb.get())) l = nl->aval;
                type_name_arg += "[" + std::to_string(m) + ":" + std::to_string(l) + "]";
            }
        } else {
            target = parse_expression();
        }

        std::unique_ptr<ExpressionNode> dim_expr = nullptr;
        if (match(TokenType::TOKEN_COMMA)) {
            if (current.type == TokenType::TOKEN_RPAREN) {
                throw std::runtime_error("[CAS-DTINPCIL] Expected dimension expression after ',' in " + fname);
            }
            dim_expr = parse_expression();
            if (current.type == TokenType::TOKEN_COMMA) {
                throw std::runtime_error("[CAS-DTINPCIL] " + fname + " accepts at most two arguments per IEEE 1800-2023 section 20.7");
            }
        }

        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing " + fname);
        return std::make_unique<ArrayBoundQueryNode>(kind, std::move(target), std::move(dim_expr), type_name_arg);
    }

    if (current.type == TokenType::TOKEN_SYS_SIZE) {
        std::string fname = current.text;
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after " + fname);
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires at least one argument per IEEE 1800-2023 section 20.7");
        }
        auto arr_expr = parse_expression();
        std::unique_ptr<ExpressionNode> dim_expr = nullptr;
        if (match(TokenType::TOKEN_COMMA)) {
            if (current.type == TokenType::TOKEN_RPAREN) {
                throw std::runtime_error("[CAS-DTINPCIL] Expected dimension expression after ',' in " + fname);
            }
            dim_expr = parse_expression();
            if (current.type == TokenType::TOKEN_COMMA) {
                throw std::runtime_error("[CAS-DTINPCIL] " + fname + " accepts at most two arguments per IEEE 1800-2023 section 20.7");
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing " + fname);
        return std::make_unique<ArrayQueryNode>(ArrayQueryType::SIZE, std::move(arr_expr), std::move(dim_expr));
    }

    if (current.type == TokenType::TOKEN_SYS_TYPENAME) {
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $typename");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $typename requires exactly one argument per IEEE 1800-2023 section 20.6");
        }

        std::string type_keyword = "";
        std::unique_ptr<ExpressionNode> arg_expr = nullptr;

        bool is_prim_keyword = (current.type == TokenType::TOKEN_LOGIC ||
                                current.type == TokenType::TOKEN_REG ||
                                current.type == TokenType::TOKEN_BIT ||
                                current.type == TokenType::TOKEN_INTEGER ||
                                current.type == TokenType::TOKEN_REAL ||
                                current.type == TokenType::TOKEN_SHORTREAL ||
                                current.type == TokenType::TOKEN_CHANDLE ||
                                current.type == TokenType::TOKEN_VOID ||
                                (current.type == TokenType::TOKEN_IDENTIFIER &&
                                 (current.text == "int" || current.text == "byte" ||
                                  current.text == "shortint" || current.text == "longint" ||
                                  current.text == "time" || current.text == "string" ||
                                  current.text == "shortreal" || current.text == "realtime")));

        if (is_prim_keyword) {
            type_keyword = current.text;
            advance();
            if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in dimension");
                auto lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' after dimension");
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(msb.get())) m = nm->aval;
                if (auto nl = dynamic_cast<NumberNode*>(lsb.get())) l = nl->aval;
                type_keyword += "[" + std::to_string(m) + ":" + std::to_string(l) + "]";
            }
        } else {
            arg_expr = parse_expression();
        }

        if (current.type == TokenType::TOKEN_COMMA) {
            throw std::runtime_error("[CAS-DTINPCIL] $typename requires exactly one argument per IEEE 1800-2023 section 20.6");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $typename");

        return std::make_unique<TypeNameNode>(std::move(arg_expr), type_keyword);
    }

    if (current.type == TokenType::TOKEN_TYPE) {
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'type'");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] type() requires an argument per IEEE 1800-2023 section 6.23");
        }

        std::string type_keyword = "";
        std::unique_ptr<ExpressionNode> arg_expr = nullptr;

        bool is_prim_keyword = (current.type == TokenType::TOKEN_LOGIC ||
                                current.type == TokenType::TOKEN_REG ||
                                current.type == TokenType::TOKEN_BIT ||
                                current.type == TokenType::TOKEN_INTEGER ||
                                current.type == TokenType::TOKEN_REAL ||
                                current.type == TokenType::TOKEN_SHORTREAL ||
                                current.type == TokenType::TOKEN_CHANDLE ||
                                current.type == TokenType::TOKEN_VOID ||
                                (current.type == TokenType::TOKEN_IDENTIFIER &&
                                 (current.text == "int" || current.text == "byte" ||
                                  current.text == "shortint" || current.text == "longint" ||
                                  current.text == "time" || current.text == "string" ||
                                  current.text == "shortreal" || current.text == "realtime")));

        if (is_prim_keyword) {
            type_keyword = current.text;
            advance();
            if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in dimension");
                auto lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' after dimension");
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(msb.get())) m = nm->aval;
                if (auto nl = dynamic_cast<NumberNode*>(lsb.get())) l = nl->aval;
                type_keyword += "[" + std::to_string(m) + ":" + std::to_string(l) + "]";
            }
        } else {
            arg_expr = parse_expression();
        }

        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing type()");
        return std::make_unique<TypeOpNode>(std::move(arg_expr), type_keyword);
    }

    if (current.type == TokenType::TOKEN_SYS_COUNTONES ||
        current.type == TokenType::TOKEN_SYS_ONEHOT ||
        current.type == TokenType::TOKEN_SYS_ONEHOT0 ||
        current.type == TokenType::TOKEN_SYS_ISUNKNOWN) {
        TokenType tt = current.type;
        std::string fname = current.text;
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after " + fname);
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires exactly one argument per IEEE 1800-2023 section 20.9");
        }
        auto operand = parse_expression();
        if (current.type == TokenType::TOKEN_COMMA) {
            throw std::runtime_error("[CAS-DTINPCIL] " + fname + " requires exactly one argument per IEEE 1800-2023 section 20.9");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing " + fname);
        VectorIntrinsicKind kind;
        if (tt == TokenType::TOKEN_SYS_COUNTONES) kind = VectorIntrinsicKind::COUNTONES;
        else if (tt == TokenType::TOKEN_SYS_ONEHOT) kind = VectorIntrinsicKind::ONEHOT;
        else if (tt == TokenType::TOKEN_SYS_ONEHOT0) kind = VectorIntrinsicKind::ONEHOT0;
        else kind = VectorIntrinsicKind::ISUNKNOWN;
        return std::make_unique<VectorIntrinsicNode>(kind, std::move(operand));
    }

    if (current.type == TokenType::TOKEN_SYS_CLOG2) {
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $clog2");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $clog2 requires exactly one argument per IEEE 1800-2023 section 20.8.1");
        }
        auto operand = parse_expression();
        if (current.type == TokenType::TOKEN_COMMA) {
            throw std::runtime_error("[CAS-DTINPCIL] $clog2 requires exactly one argument per IEEE 1800-2023 section 20.8.1");
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $clog2");
        return std::make_unique<Clog2Node>(std::move(operand));
    }

    if (current.type == TokenType::TOKEN_SYS_COUNTBITS) {
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $countbits");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $countbits requires between 2 and 5 arguments per IEEE 1800-2023 section 20.9");
        }
        auto target = parse_expression();
        std::vector<std::unique_ptr<ExpressionNode>> control_bits;
        while (match(TokenType::TOKEN_COMMA)) {
            control_bits.push_back(parse_expression());
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $countbits");
        size_t total_args = 1 + control_bits.size();
        if (total_args < 2 || total_args > 5) {
            throw std::runtime_error("[CAS-DTINPCIL] $countbits requires between 2 and 5 arguments per IEEE 1800-2023 section 20.9");
        }
        return std::make_unique<CountBitsNode>(std::move(target), std::move(control_bits));
    }

    if (current.type == TokenType::TOKEN_SYS_SFORMATF) {
        advance();
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after $sformatf");
        if (current.type == TokenType::TOKEN_RPAREN) {
            throw std::runtime_error("[CAS-DTINPCIL] $sformatf requires at least 1 argument per IEEE 1800-2023 section 20.14");
        }
        std::vector<std::unique_ptr<ExpressionNode>> args;
        args.push_back(parse_expression());
        while (match(TokenType::TOKEN_COMMA)) {
            args.push_back(parse_expression());
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $sformatf");
        return std::make_unique<SFormatfNode>(std::move(args));
    }

    if (current.type == TokenType::TOKEN_ROSE || current.type == TokenType::TOKEN_FELL ||
        current.type == TokenType::TOKEN_STABLE || current.type == TokenType::TOKEN_PAST) {
        TokenType fn_tok = current.type;
        std::string fn_name = current.text;
        advance();
        SysSampledFuncType sft;
        if (fn_tok == TokenType::TOKEN_ROSE) sft = SysSampledFuncType::ROSE;
        else if (fn_tok == TokenType::TOKEN_FELL) sft = SysSampledFuncType::FELL;
        else if (fn_tok == TokenType::TOKEN_STABLE) sft = SysSampledFuncType::STABLE;
        else sft = SysSampledFuncType::PAST;

        expect(TokenType::TOKEN_LPAREN, "Expected '(' after " + fn_name);
        auto expr = parse_expression();
        std::unique_ptr<ExpressionNode> cycles_expr = nullptr;
        if (match(TokenType::TOKEN_COMMA)) {
            if (current.type != TokenType::TOKEN_COMMA && current.type != TokenType::TOKEN_RPAREN) {
                cycles_expr = parse_expression();
            }
            while (match(TokenType::TOKEN_COMMA)) {
                if (current.type != TokenType::TOKEN_RPAREN) {
                    if (match(TokenType::TOKEN_AT)) {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            match(TokenType::TOKEN_RPAREN);
                        } else {
                            if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                        }
                    } else {
                        auto dummy = parse_expression();
                        (void)dummy;
                    }
                }
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing " + fn_name);
        return std::make_unique<SysSampledFuncNode>(sft, fn_name, std::move(expr), std::move(cycles_expr));
    }

    if (match(TokenType::TOKEN_SUPER)) {
        if (match(TokenType::TOKEN_DOT)) {
            std::string sub_name;
            if (current.type == TokenType::TOKEN_NEW) {
                sub_name = "new";
                advance();
            } else {
                sub_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after 'super.'");
            }
            if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                return std::make_unique<MethodCallNode>("super", sub_name, std::move(parsed.args), nullptr, std::move(parsed.arg_names));
            } else {
                return std::make_unique<MemberAccessNode>("super", sub_name);
            }
        }
        return std::make_unique<IdentifierNode>("super");
    }

    if (match(TokenType::TOKEN_THIS)) {
        if (match(TokenType::TOKEN_DOT)) {
            std::string path = "this";
            std::string sub_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after 'this.'");
            while (match(TokenType::TOKEN_DOT)) {
                path += "." + sub_name;
                sub_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
            }
            if (sub_name == "randomize") {
                if (match(TokenType::TOKEN_LPAREN)) {
                    if (current.type != TokenType::TOKEN_RPAREN) {
                        while (true) {
                            parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                }
                std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                if (match(TokenType::TOKEN_WITH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with argument list");
                    }
                    inline_constraints = parse_inline_constraint_block();
                }
                std::unique_ptr<ExpressionNode> rand_target = (path == "this") ?
                    std::unique_ptr<ExpressionNode>(std::make_unique<ThisNode>()) :
                    std::unique_ptr<ExpressionNode>(std::make_unique<MemberAccessNode>(path, sub_name));
                return std::make_unique<RandomizeCallNode>(std::move(rand_target), std::move(inline_constraints));
            }
            std::unique_ptr<ExpressionNode> res = nullptr;
            if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                res = std::make_unique<MethodCallNode>(path, sub_name, std::move(parsed.args), nullptr, std::move(parsed.arg_names));
            } else {
                res = std::make_unique<MemberAccessNode>(path, sub_name);
            }
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    auto lsb = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    res = std::make_unique<IndexSelectNode>(path + "." + sub_name, std::move(msb), std::move(lsb));
                } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                    auto w = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    auto part_node = std::make_unique<IndexSelectNode>(path + "." + sub_name, std::move(msb), std::move(w));
                    part_node->is_plus_colon = true;
                    res = std::move(part_node);
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    auto w = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    auto part_node = std::make_unique<IndexSelectNode>(path + "." + sub_name, std::move(msb), std::move(w));
                    part_node->is_minus_colon = true;
                    res = std::move(part_node);
                } else {
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                    res = std::make_unique<IndexSelectNode>(path + "." + sub_name, std::move(msb), nullptr);
                }
            }
            return res;
        }
        return std::make_unique<ThisNode>();
    }

    if (current.type == TokenType::TOKEN_STRING) {
        std::string s = current.text;
        advance();
        return std::make_unique<StringNode>(s);
    }

    if (current.type == TokenType::TOKEN_SIGNED) {
        if (peek_token().type == TokenType::TOKEN_APOSTROPHE) {
            advance(); // consume 'signed'
            advance(); // consume '''
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in signed cast expression");
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing signed cast expression");
            return std::make_unique<StaticCastExprNode>(CastKind::SIGNED, std::move(cast_expr));
        }
    }

    if (current.type == TokenType::TOKEN_UNSIGNED) {
        if (peek_token().type == TokenType::TOKEN_APOSTROPHE) {
            advance(); // consume 'unsigned'
            advance(); // consume '''
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in unsigned cast expression");
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing unsigned cast expression");
            return std::make_unique<StaticCastExprNode>(CastKind::UNSIGNED, std::move(cast_expr));
        }
    }

    if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
        current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_INTEGER ||
        current.type == TokenType::TOKEN_REAL || current.type == TokenType::TOKEN_SHORTREAL) {
        if (peek_token().type == TokenType::TOKEN_APOSTROPHE) {
            std::string tname = current.text;
            advance(); // consume type token
            advance(); // consume '''
            if (match(TokenType::TOKEN_LBRACE)) {
                std::vector<std::unique_ptr<ExpressionNode>> elements;
                if (!match(TokenType::TOKEN_RBRACE)) {
                    while (true) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string var_name = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier after '.' in pattern");
                            elements.push_back(std::make_unique<IdentifierNode>("." + var_name));
                        } else if (current.type == TokenType::TOKEN_DEFAULT && peek_token().type == TokenType::TOKEN_COLON) {
                            advance(); advance();
                            auto val = parse_expression();
                            elements.push_back(std::make_unique<PatternMemberNode>("default", std::move(val)));
                        } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                            std::string mname = current.text;
                            advance(); advance();
                            auto val = parse_expression();
                            elements.push_back(std::make_unique<PatternMemberNode>(mname, std::move(val)));
                        } else {
                            auto first_expr = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                auto val = parse_expression();
                                elements.push_back(std::make_unique<PatternMemberNode>("", std::move(val)));
                            } else {
                                elements.push_back(std::move(first_expr));
                            }
                        }
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing assignment pattern");
                }
                auto pat = std::make_unique<UnpackedConcatNode>(std::move(elements), true);
                return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, tname, std::move(pat));
            }
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
            return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, tname, std::move(cast_expr));
        }
    }

    if (match(TokenType::TOKEN_APOSTROPHE)) {
        if (match(TokenType::TOKEN_LBRACE)) {
            std::vector<std::unique_ptr<ExpressionNode>> elements;
            if (match(TokenType::TOKEN_RBRACE)) {
                return std::make_unique<UnpackedConcatNode>(std::move(elements), true);
            }
            while (true) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string var_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier after '.' in pattern");
                    elements.push_back(std::make_unique<IdentifierNode>("." + var_name));
                } else if (current.type == TokenType::TOKEN_DEFAULT && peek_token().type == TokenType::TOKEN_COLON) {
                    advance(); // consume 'default'
                    advance(); // consume ':'
                    auto val = parse_expression();
                    elements.push_back(std::make_unique<PatternMemberNode>("default", std::move(val)));
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                    std::string mname = current.text;
                    advance(); // consume identifier
                    advance(); // consume ':'
                    auto val = parse_expression();
                    elements.push_back(std::make_unique<PatternMemberNode>(mname, std::move(val)));
                } else {
                    auto first_expr = parse_expression();
                    if (elements.empty() && match(TokenType::TOKEN_LBRACE)) {
                        auto inner_first = parse_expression();
                        std::unique_ptr<ExpressionNode> target;
                        if (match(TokenType::TOKEN_COMMA)) {
                            std::vector<std::unique_ptr<ExpressionNode>> concat_elems;
                            concat_elems.push_back(std::move(inner_first));
                            do {
                                concat_elems.push_back(parse_expression());
                            } while (match(TokenType::TOKEN_COMMA));
                            target = std::make_unique<ConcatNode>(std::move(concat_elems));
                        } else {
                            target = std::move(inner_first);
                        }
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing inner replication target");
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing replication expression");
                        return std::make_unique<ReplicateNode>(std::move(first_expr), std::move(target));
                    }
                    if (match(TokenType::TOKEN_COLON)) {
                        auto val = parse_expression();
                        elements.push_back(std::make_unique<PatternMemberNode>("", std::move(val)));
                    } else {
                        elements.push_back(std::move(first_expr));
                    }
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing assignment pattern");
            return std::make_unique<UnpackedConcatNode>(std::move(elements), true);
        }
        throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + ": Unexpected token after '\'': '" + current.text + "'");
    }

    if (current.type == TokenType::TOKEN_NUMBER) {
        if (current.is_real) {
            double r = current.real_val;
            bool is_time_lit = current.is_time_literal;
            double t_fs_real = current.time_fs_real;
            uint64_t t_fs = current.time_fs;
            advance();
            auto rnode = std::make_unique<NumberNode>(r);
            rnode->is_time_literal = is_time_lit;
            rnode->time_fs_real = t_fs_real;
            rnode->time_fs = t_fs;
            return rnode;
        }
        uint64_t a = current.num_val;
        uint64_t b = current.bval;
        uint32_t w = current.width;
        bool s = current.is_signed;
        bool is_sz = current.is_sized;
        bool is_unb = false;
        char unb_c = 0;
        if (current.text.size() == 2 && current.text[0] == '\'') {
            char c = current.text[1];
            if (c == '0' || c == '1' || c == 'x' || c == 'X' || c == 'z' || c == 'Z') {
                is_unb = true;
                unb_c = c;
            }
        }
        bool is_time_lit = current.is_time_literal;
        double t_fs_real = current.time_fs_real;
        uint64_t t_fs = current.time_fs;
        auto w_a = std::move(current.wide_aval);
        auto w_b = std::move(current.wide_bval);
        advance();
        if (match(TokenType::TOKEN_APOSTROPHE)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in size cast expression");
            if (a == 0) {
                throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + ": [CAS-DTINPCIL] Size cast bit width must be positive integer (got 0) per IEEE 1800-2023 section 6.24.1");
            }
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing size cast expression");
            return std::make_unique<StaticCastExprNode>(static_cast<uint32_t>(a), std::move(cast_expr));
        }
        auto node = std::make_unique<NumberNode>(a, b, w, s);
        node->explicit_size = is_sz;
        node->is_unbased = is_unb;
        node->unbased_char = unb_c;
        node->is_time_literal = is_time_lit;
        node->time_fs_real = t_fs_real;
        node->time_fs = t_fs;
        node->wide_aval = std::move(w_a);
        node->wide_bval = std::move(w_b);
        return node;
    }

    if (current.type == TokenType::TOKEN_IDENTIFIER) {
        std::string raw_name = current.text;
        bool had_hash = (peek_token().type == TokenType::TOKEN_HASH);
        std::string name = current.text;
        if (is_class(current.text) || peek_token().type == TokenType::TOKEN_HASH) {
            name = parse_class_type_and_specialize();
        } else {
            advance();
        }

        if (match(TokenType::TOKEN_COLON_COLON)) {
            if (!had_hash && is_class(raw_name)) {
                ClassNode* cl_def = find_class(raw_name);
                if (cl_def && (!cl_def->parameters.empty() || cl_def->is_parameterized)) {
                    throw std::runtime_error("Accessing member of parameterized class '" + raw_name + "' using unspecialized class name is illegal per IEEE 1800-2023 8.25.1");
                }
            }
            std::string member = "";
            if (current.type == TokenType::TOKEN_NEW) {
                member = "new";
                advance();
            } else {
                member = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '::'");
            }
            if (match(TokenType::TOKEN_HASH)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in specialization");
                int pdepth = 1;
                while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                    else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                    advance();
                }
            }
            while (match(TokenType::TOKEN_COLON_COLON)) {
                name = name + "::" + member;
                if (current.type == TokenType::TOKEN_NEW) {
                    member = "new";
                    advance();
                } else {
                    member = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '::'");
                }
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in specialization");
                    int pdepth = 1;
                    while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                        else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                        advance();
                    }
                }
            }
            if (member == "new") {
                std::vector<std::unique_ptr<ExpressionNode>> args;
                std::vector<std::string> arg_names;
                if (match(TokenType::TOKEN_LPAREN)) {
                    auto parsed = parse_call_argument_list();
                    args = std::move(parsed.args);
                    arg_names = std::move(parsed.arg_names);
                }
                return std::make_unique<ClassNewNode>(name, std::move(args), std::move(arg_names));
            }
            if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                const LetDeclNode* let_decl = find_visible_let(name + "::" + member);
                if (let_decl) {
                    return expand_let(let_decl, std::move(parsed.args), parsed.arg_names);
                }
                if (match(TokenType::TOKEN_WITH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with argument list");
                    }
                    expect(TokenType::TOKEN_LBRACE, "Expected '{' after 'with'");
                    int wdepth = 1;
                    while (wdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LBRACE) wdepth++;
                        else if (current.type == TokenType::TOKEN_RBRACE) wdepth--;
                        advance();
                    }
                }
                std::unique_ptr<ExpressionNode> scall = std::make_unique<StaticMethodCallNode>(name, member, std::move(parsed.args), std::move(parsed.arg_names));
                while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                    if (match(TokenType::TOKEN_DOT)) {
                        std::string mem = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                        if (match(TokenType::TOKEN_LPAREN)) {
                            auto m_args = parse_call_argument_list();
                            auto mcall = std::make_unique<MethodCallNode>("", mem, std::move(m_args.args), nullptr, m_args.arg_names, std::move(scall));
                            scall = std::move(mcall);
                        } else {
                            auto member_node = std::make_unique<MemberAccessNode>("", mem);
                            member_node->index_expr = std::move(scall);
                            scall = std::move(member_node);
                        }
                    } else if (match(TokenType::TOKEN_LBRACKET)) {
                        auto msb = parse_expression();
                        if (match(TokenType::TOKEN_COLON)) {
                            auto lsb = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                            node->index_expr = std::move(scall);
                            scall = std::move(node);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                            node->index_expr = std::move(scall);
                            scall = std::move(node);
                        }
                    }
                }
                return scall;
            }
            const LetDeclNode* let_decl = find_visible_let(name + "::" + member);
            if (let_decl && let_decl->ports.empty()) {
                return expand_let(let_decl, {}, {});
            }
            if (match(TokenType::TOKEN_APOSTROPHE)) {
                if (match(TokenType::TOKEN_LBRACE)) {
                    std::vector<std::unique_ptr<ExpressionNode>> elements;
                    if (!match(TokenType::TOKEN_RBRACE)) {
                        while (true) {
                            if (match(TokenType::TOKEN_DOT)) {
                                std::string var_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier after '.' in pattern");
                                elements.push_back(std::make_unique<IdentifierNode>("." + var_name));
                            } else if (current.type == TokenType::TOKEN_DEFAULT && peek_token().type == TokenType::TOKEN_COLON) {
                                advance(); advance();
                                auto val = parse_expression();
                                elements.push_back(std::make_unique<PatternMemberNode>("default", std::move(val)));
                            } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                                std::string mname = current.text;
                                advance(); advance();
                                auto val = parse_expression();
                                elements.push_back(std::make_unique<PatternMemberNode>(mname, std::move(val)));
                            } else {
                                auto first_expr = parse_expression();
                                if (match(TokenType::TOKEN_COLON)) {
                                    auto val = parse_expression();
                                    elements.push_back(std::make_unique<PatternMemberNode>("", std::move(val)));
                                } else {
                                    elements.push_back(std::move(first_expr));
                                }
                            }
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing assignment pattern");
                    }
                    auto pat = std::make_unique<UnpackedConcatNode>(std::move(elements), true);
                    return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, name + "::" + member, std::move(pat));
                }
                expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
                auto cast_expr = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
                std::string full_tname = name + "::" + member;
                auto pit = global_packages.find(name);
                bool valid = false;
                if (pit != global_packages.end()) {
                    if (pit->second->enum_typedefs.count(member) ||
                        pit->second->struct_typedefs.count(member) ||
                        pit->second->simple_typedefs.count(member) ||
                        pit->second->class_map.count(member)) {
                        valid = true;
                    }
                }
                if (!valid) {
                    throw std::runtime_error("[CAS-DTINPCIL] Undefined or unresolved type identifier in static cast per IEEE 1800-2023 section 6.24.1: '" + full_tname + "'");
                }
                return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, full_tname, std::move(cast_expr));
            }
            if (global_packages.find(name) != global_packages.end()) {
                if (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LPAREN) {
                    name = name + "::" + member;
                } else {
                    return std::make_unique<IdentifierNode>(name + "::" + member);
                }
            } else if (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LPAREN) {
                name = name + "::" + member;
            } else {
                return std::make_unique<StaticMemberAccessNode>(name, member);
            }
        }

        if (name == "randomize") {
            if (match(TokenType::TOKEN_LPAREN)) {
                if (current.type != TokenType::TOKEN_RPAREN) {
                    while (true) {
                        parse_expression();
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
            }
            std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
            if (match(TokenType::TOKEN_WITH)) {
                inline_constraints = parse_inline_constraint_block();
            }
            return std::make_unique<RandomizeCallNode>(std::make_unique<ThisNode>(), std::move(inline_constraints));
        }

        // Cast expression: identifier followed by ''' then '(' or '{'
        if (match(TokenType::TOKEN_APOSTROPHE)) {
            if (match(TokenType::TOKEN_LBRACE)) {
                std::vector<std::unique_ptr<ExpressionNode>> elements;
                if (!match(TokenType::TOKEN_RBRACE)) {
                    while (true) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string var_name = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier after '.' in pattern");
                            elements.push_back(std::make_unique<IdentifierNode>("." + var_name));
                        } else if (current.type == TokenType::TOKEN_DEFAULT && peek_token().type == TokenType::TOKEN_COLON) {
                            advance(); advance();
                            auto val = parse_expression();
                            elements.push_back(std::make_unique<PatternMemberNode>("default", std::move(val)));
                        } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                            std::string mname = current.text;
                            advance(); advance();
                            auto val = parse_expression();
                            elements.push_back(std::make_unique<PatternMemberNode>(mname, std::move(val)));
                        } else {
                            auto first_expr = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                auto val = parse_expression();
                                elements.push_back(std::make_unique<PatternMemberNode>("", std::move(val)));
                            } else {
                                elements.push_back(std::move(first_expr));
                            }
                        }
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing assignment pattern");
                }
                auto pat = std::make_unique<UnpackedConcatNode>(std::move(elements), true);
                return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, name, std::move(pat));
            }
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
            if (name == "signed") {
                return std::make_unique<StaticCastExprNode>(CastKind::SIGNED, std::move(cast_expr));
            }
            if (name == "unsigned") {
                return std::make_unique<StaticCastExprNode>(CastKind::UNSIGNED, std::move(cast_expr));
            }
            uint32_t csize = 0;
            if (is_constant_size_param(name, csize)) {
                if (csize == 0) {
                    throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + ": [CAS-DTINPCIL] Size cast bit width must be positive integer (got 0) name=" + name + " per IEEE 1800-2023 section 6.24.1");
                }
                auto node = std::make_unique<StaticCastExprNode>(csize, std::move(cast_expr));
                node->target_type_name = name;
                return node;
            }
            if (!is_type_identifier(name)) {
                bool is_param = false;
                if (current_parsing_module) {
                    for (const auto& p : current_parsing_module->parameters) {
                        if (p.name == name) { is_param = true; break; }
                    }
                    if (current_parsing_module->explicit_imports.count(name)) {
                        is_param = true;
                    }
                    for (const auto& pkg : current_parsing_module->wildcard_imports) {
                        auto pit = global_packages.find(pkg);
                        if (pit != global_packages.end() && pit->second->param_constants.count(name)) {
                            is_param = true;
                            break;
                        }
                    }
                }
                if (!is_param) {
                    for (const auto& kv : global_packages) {
                        if (kv.second->param_constants.count(name)) {
                            is_param = true;
                            break;
                        }
                    }
                }
                if (is_param) {
                    auto node = std::make_unique<StaticCastExprNode>(32, std::move(cast_expr));
                    node->target_type_name = name;
                    return node;
                }
                throw std::runtime_error("[CAS-DTINPCIL] Undefined or unresolved type identifier in static cast per IEEE 1800-2023 section 6.24.1: '" + name + "'");
            }
            return std::make_unique<StaticCastExprNode>(CastKind::TYPE, 0, name, std::move(cast_expr));
        }

        // Method call or Member access: identifier followed by '.'
        if (match(TokenType::TOKEN_DOT)) {
            std::string sub_name;
            if (current.type == TokenType::TOKEN_IDENTIFIER ||
                current.type == TokenType::TOKEN_GATE_AND ||
                current.type == TokenType::TOKEN_GATE_OR ||
                current.type == TokenType::TOKEN_GATE_XOR ||
                current.type == TokenType::TOKEN_OR ||
                current.type == TokenType::TOKEN_UNIQUE) {
                sub_name = current.text;
                advance();
            } else {
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
            }
            if (sub_name == "randomize") {
                if (match(TokenType::TOKEN_LPAREN)) {
                    if (current.type != TokenType::TOKEN_RPAREN) {
                        while (true) {
                            parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                }
                std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                if (match(TokenType::TOKEN_WITH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with argument list");
                    }
                    inline_constraints = parse_inline_constraint_block();
                }
                return std::make_unique<RandomizeCallNode>(std::make_unique<IdentifierNode>(name), std::move(inline_constraints));
            }
            if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                std::unique_ptr<ExpressionNode> with_expr = nullptr;
                if (match(TokenType::TOKEN_WITH)) {
                    if (current.type == TokenType::TOKEN_LBRACE) {
                        parse_inline_constraint_block();
                    } else {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                        with_expr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                    }
                }
                std::unique_ptr<ExpressionNode> call_res = std::make_unique<MethodCallNode>(name, sub_name, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                    if (match(TokenType::TOKEN_DOT)) {
                        std::string sub_mem = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                        auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                        member_node->index_expr = std::move(call_res);
                        call_res = std::move(member_node);
                    } else if (match(TokenType::TOKEN_LBRACKET)) {
                        auto msb = parse_expression();
                        if (match(TokenType::TOKEN_COLON)) {
                            auto lsb = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                            node->index_expr = std::move(call_res);
                            call_res = std::move(node);
                        } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                            auto width = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                            node->is_plus_colon = true;
                            node->index_expr = std::move(call_res);
                            call_res = std::move(node);
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            auto width = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                            node->is_minus_colon = true;
                            node->index_expr = std::move(call_res);
                            call_res = std::move(node);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                            node->index_expr = std::move(call_res);
                            call_res = std::move(node);
                        }
                    }
                }
                return call_res;
            } else if (match(TokenType::TOKEN_WITH)) {
                std::unique_ptr<ExpressionNode> with_expr = nullptr;
                if (current.type == TokenType::TOKEN_LBRACE) {
                    parse_inline_constraint_block();
                } else {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                    with_expr = parse_expression();
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                }
                return std::make_unique<MethodCallNode>(name, sub_name, std::vector<std::unique_ptr<ExpressionNode>>(), std::move(with_expr));
            } else if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb = parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    auto lsb = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    return std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb), std::move(lsb));
                } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                    auto width = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    auto node = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb), std::move(width));
                    node->is_plus_colon = true;
                    return node;
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    auto width = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                    auto node = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb), std::move(width));
                    node->is_minus_colon = true;
                    return node;
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                if (match(TokenType::TOKEN_DOT)) {
                    std::string first_mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                    if (first_mem == "randomize") {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                        if (match(TokenType::TOKEN_WITH)) {
                            inline_constraints = parse_inline_constraint_block();
                        }
                        auto target = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb));
                        return std::make_unique<RandomizeCallNode>(std::move(target), std::move(inline_constraints));
                    }
                    if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed = parse_call_argument_list();
                        std::unique_ptr<ExpressionNode> with_expr = nullptr;
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                        auto target = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb));
                        auto call_res = std::make_unique<MethodCallNode>("", first_mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                        call_res->target_expr = std::move(target);
                        std::unique_ptr<ExpressionNode> res_expr = std::move(call_res);
                        while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                            if (match(TokenType::TOKEN_DOT)) {
                                std::string sub_mem = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                                auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                                member_node->index_expr = std::move(res_expr);
                                res_expr = std::move(member_node);
                            } else if (match(TokenType::TOKEN_LBRACKET)) {
                                auto msb_n = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index");
                                auto idx_n = std::make_unique<IndexSelectNode>("", std::move(msb_n));
                                idx_n->index_expr = std::move(res_expr);
                                res_expr = std::move(idx_n);
                            }
                        }
                        return res_expr;
                    }
                    if (!dynamic_cast<NumberNode*>(msb.get())) {
                        std::unique_ptr<ExpressionNode> res_expr = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb));
                        auto first_node = std::make_unique<MemberAccessNode>("", first_mem);
                        first_node->index_expr = std::move(res_expr);
                        res_expr = std::move(first_node);
                        while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                            if (match(TokenType::TOKEN_DOT)) {
                                std::string sub_mem = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                                if (match(TokenType::TOKEN_LPAREN)) {
                                    auto parsed = parse_call_argument_list();
                                    std::unique_ptr<ExpressionNode> with_expr = nullptr;
                                    if (match(TokenType::TOKEN_WITH)) {
                                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                                        with_expr = parse_expression();
                                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                                    }
                                    auto call_res = std::make_unique<MethodCallNode>("", sub_mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                                    call_res->target_expr = std::move(res_expr);
                                    res_expr = std::move(call_res);
                                } else {
                                    auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                                    member_node->index_expr = std::move(res_expr);
                                    res_expr = std::move(member_node);
                                }
                            } else if (match(TokenType::TOKEN_LBRACKET)) {
                                auto msb_n = parse_expression();
                                if (match(TokenType::TOKEN_COLON)) {
                                    auto lsb_n = parse_expression();
                                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                    auto node = std::make_unique<IndexSelectNode>("", std::move(msb_n), std::move(lsb_n));
                                    node->index_expr = std::move(res_expr);
                                    res_expr = std::move(node);
                                } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                    auto width_n = parse_expression();
                                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                    auto node = std::make_unique<IndexSelectNode>("", std::move(msb_n), std::move(width_n));
                                    node->is_plus_colon = true;
                                    node->index_expr = std::move(res_expr);
                                    res_expr = std::move(node);
                                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                    auto width_n = parse_expression();
                                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                    auto node = std::make_unique<IndexSelectNode>("", std::move(msb_n), std::move(width_n));
                                    node->is_minus_colon = true;
                                    node->index_expr = std::move(res_expr);
                                    res_expr = std::move(node);
                                } else {
                                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                                    auto node = std::make_unique<IndexSelectNode>("", std::move(msb_n));
                                    node->index_expr = std::move(res_expr);
                                    res_expr = std::move(node);
                                }
                            }
                        }
                        return res_expr;
                    }
                    std::string idx_str = std::to_string(dynamic_cast<NumberNode*>(msb.get())->aval);
                    std::string path = name + "." + sub_name + "[" + idx_str + "]";
                    std::string mem = first_mem;
                    while (match(TokenType::TOKEN_DOT)) {
                        path += "." + mem;
                        mem = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                    }
                    if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        return std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(lsb));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        return node;
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        return node;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                    auto idx_node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb));
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        idx_node->has_bit_select = true;
                        idx_node->bit_msb_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                            idx_node->is_plus_colon = true;
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                            idx_node->is_minus_colon = true;
                        } else if (match(TokenType::TOKEN_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing 2D bit select");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto extra = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_plus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_minus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        idx_node->extra_indices.push_back(std::move(extra));
                    }
                }
                    }
                    std::unique_ptr<ExpressionNode> res_expr = std::move(idx_node);
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                    if (mem == "randomize") {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                        if (match(TokenType::TOKEN_WITH)) {
                            inline_constraints = parse_inline_constraint_block();
                        }
                        res_expr = std::make_unique<RandomizeCallNode>(std::move(res_expr), std::move(inline_constraints));
                    } else if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed = parse_call_argument_list();
                        std::unique_ptr<ExpressionNode> with_expr = nullptr;
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                        auto call_res = std::make_unique<MethodCallNode>("", mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                        call_res->target_expr = std::move(res_expr);
                        res_expr = std::move(call_res);
                    } else {
                        auto member_node = std::make_unique<MemberAccessNode>("", mem);
                        member_node->index_expr = std::move(res_expr);
                        res_expr = std::move(member_node);
                    }
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    }
                }
            }
            return res_expr;
                }
                if (match(TokenType::TOKEN_APOSTROPHE)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
                    auto cast_expr = parse_expression();
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
                    std::string cast_name = path + "." + mem;
                    uint32_t csize = 0;
                    if (is_constant_size_param(cast_name, csize)) {
                        auto node = std::make_unique<StaticCastExprNode>(csize, std::move(cast_expr));
                        node->target_type_name = cast_name;
                        return node;
                    }
                    auto node = std::make_unique<StaticCastExprNode>(csize > 0 ? csize : 32, std::move(cast_expr));
                    node->target_type_name = cast_name;
                    return node;
                }
                return std::make_unique<MemberAccessNode>(path, mem);
                }
                auto idx_node = std::make_unique<IndexSelectNode>(name + "." + sub_name, std::move(msb));
                if (match(TokenType::TOKEN_LBRACKET)) {
                    idx_node->has_bit_select = true;
                    idx_node->bit_msb_expr = parse_expression();
                    if (match(TokenType::TOKEN_PLUS_COLON)) {
                        idx_node->bit_lsb_expr = parse_expression();
                        idx_node->is_plus_colon = true;
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        idx_node->bit_lsb_expr = parse_expression();
                        idx_node->is_minus_colon = true;
                    } else if (match(TokenType::TOKEN_COLON)) {
                        idx_node->bit_lsb_expr = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing 2D bit select");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto extra = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_plus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_minus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        idx_node->extra_indices.push_back(std::move(extra));
                    }
                }
                }
                std::unique_ptr<ExpressionNode> res_expr = std::move(idx_node);
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                    if (mem == "randomize") {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                        if (match(TokenType::TOKEN_WITH)) {
                            inline_constraints = parse_inline_constraint_block();
                        }
                        res_expr = std::make_unique<RandomizeCallNode>(std::move(res_expr), std::move(inline_constraints));
                    } else if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed = parse_call_argument_list();
                        std::unique_ptr<ExpressionNode> with_expr = nullptr;
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                        auto call_res = std::make_unique<MethodCallNode>("", mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                        call_res->target_expr = std::move(res_expr);
                        res_expr = std::move(call_res);
                    } else {
                        auto member_node = std::make_unique<MemberAccessNode>("", mem);
                        member_node->index_expr = std::move(res_expr);
                        res_expr = std::move(member_node);
                    }
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    }
                }
            }
            return res_expr;
            } else {
                std::string path = name;
                std::string mem = sub_name;
                while (match(TokenType::TOKEN_DOT)) {
                    path += "." + mem;
                    mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                }
                if (match(TokenType::TOKEN_LPAREN)) {
                    auto parsed = parse_call_argument_list();
                    std::unique_ptr<ExpressionNode> with_expr = nullptr;
                    if (match(TokenType::TOKEN_WITH)) {
                        if (current.type == TokenType::TOKEN_LBRACE) {
                            parse_inline_constraint_block();
                        } else {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                    }
                    std::unique_ptr<ExpressionNode> call_res = std::make_unique<MethodCallNode>(path, mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                    while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string sub_mem = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                            auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                            member_node->index_expr = std::move(call_res);
                            call_res = std::move(member_node);
                        } else if (match(TokenType::TOKEN_LBRACKET)) {
                            auto msb = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                auto lsb = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                auto width = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                                node->is_plus_colon = true;
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                auto width = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                                node->is_minus_colon = true;
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else {
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            }
                        }
                    }
                    return call_res;
                } else if (match(TokenType::TOKEN_WITH)) {
                    std::unique_ptr<ExpressionNode> with_expr = nullptr;
                    if (current.type == TokenType::TOKEN_LBRACE) {
                        parse_inline_constraint_block();
                    } else {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                        with_expr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                    }
                    return std::make_unique<MethodCallNode>(path, mem, std::vector<std::unique_ptr<ExpressionNode>>(), std::move(with_expr));
                }
                if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        return std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(lsb));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        return node;
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        return node;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                    auto idx_node = std::make_unique<IndexSelectNode>(path + "." + mem, std::move(msb));
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        idx_node->has_bit_select = true;
                        idx_node->bit_msb_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                            idx_node->is_plus_colon = true;
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                            idx_node->is_minus_colon = true;
                        } else if (match(TokenType::TOKEN_COLON)) {
                            idx_node->bit_lsb_expr = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing 2D bit select");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto extra = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_plus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_minus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        idx_node->extra_indices.push_back(std::move(extra));
                    }
                }
                    }
                    std::unique_ptr<ExpressionNode> res_expr = std::move(idx_node);
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                    if (mem == "randomize") {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                        if (match(TokenType::TOKEN_WITH)) {
                            inline_constraints = parse_inline_constraint_block();
                        }
                        res_expr = std::make_unique<RandomizeCallNode>(std::move(res_expr), std::move(inline_constraints));
                    } else if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed = parse_call_argument_list();
                        std::unique_ptr<ExpressionNode> with_expr = nullptr;
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                        auto call_res = std::make_unique<MethodCallNode>("", mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                        call_res->target_expr = std::move(res_expr);
                        res_expr = std::move(call_res);
                    } else {
                        auto member_node = std::make_unique<MemberAccessNode>("", mem);
                        member_node->index_expr = std::move(res_expr);
                        res_expr = std::move(member_node);
                    }
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    }
                }
            }
            return res_expr;
                }
                if (match(TokenType::TOKEN_APOSTROPHE)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
                    auto cast_expr = parse_expression();
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
                    std::string cast_name = path + "." + mem;
                    uint32_t csize = 0;
                    if (is_constant_size_param(cast_name, csize)) {
                        auto node = std::make_unique<StaticCastExprNode>(csize, std::move(cast_expr));
                        node->target_type_name = cast_name;
                        return node;
                    }
                    auto node = std::make_unique<StaticCastExprNode>(csize > 0 ? csize : 32, std::move(cast_expr));
                    node->target_type_name = cast_name;
                    return node;
                }
                return std::make_unique<MemberAccessNode>(path, mem);
            }
        }

        // Function call: identifier followed immediately by '('
        if (match(TokenType::TOKEN_LPAREN)) {
            auto parsed = parse_call_argument_list();
            const LetDeclNode* let_decl = find_visible_let(name);
            if (let_decl) {
                return expand_let(let_decl, std::move(parsed.args), parsed.arg_names);
            }
            std::unique_ptr<ExpressionNode> fcall = std::make_unique<FunctionCallNode>(name, std::move(parsed.args), std::move(parsed.arg_names));
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                    if (match(TokenType::TOKEN_LPAREN)) {
                        auto m_args = parse_call_argument_list();
                        auto mcall = std::make_unique<MethodCallNode>("", mem, std::move(m_args.args), nullptr, m_args.arg_names, std::move(fcall));
                        fcall = std::move(mcall);
                    } else {
                        auto member_node = std::make_unique<MemberAccessNode>("", mem);
                        member_node->index_expr = std::move(fcall);
                        fcall = std::move(member_node);
                    }
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                        node->index_expr = std::move(fcall);
                        fcall = std::move(node);
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        node->index_expr = std::move(fcall);
                        fcall = std::move(node);
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        node->index_expr = std::move(fcall);
                        fcall = std::move(node);
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                        node->index_expr = std::move(fcall);
                        fcall = std::move(node);
                    }
                }
            }
            if (match(TokenType::TOKEN_APOSTROPHE)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
                auto cast_expr = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
                uint32_t sz = 0;
                try {
                    sz = static_cast<uint32_t>(eval_const_expr(fcall.get()));
                } catch (...) {
                    sz = 0;
                }
                auto cast_node = std::make_unique<StaticCastExprNode>(sz > 0 ? sz : 32, std::move(cast_expr));
                cast_node->size_expr = std::move(fcall);
                return cast_node;
            }
            return fcall;
        }

        const LetDeclNode* let_decl_noargs = find_visible_let(name);
        if (let_decl_noargs && let_decl_noargs->ports.empty()) {
            return expand_let(let_decl_noargs, {}, {});
        }

        if (match(TokenType::TOKEN_LBRACKET)) {
            auto msb = parse_expression();
            if (match(TokenType::TOKEN_COLON)) {
                auto lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                return std::make_unique<IndexSelectNode>(name, std::move(msb), std::move(lsb));
            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                auto width = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                auto node = std::make_unique<IndexSelectNode>(name, std::move(msb), std::move(width));
                node->is_plus_colon = true;
                return node;
            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                auto width = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                auto node = std::make_unique<IndexSelectNode>(name, std::move(msb), std::move(width));
                node->is_minus_colon = true;
                return node;
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
            if (match(TokenType::TOKEN_DOT)) {
                std::string mem = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                while (match(TokenType::TOKEN_DOT)) {
                    mem += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                }
                if (match(TokenType::TOKEN_LPAREN)) {
                    std::string idx_str = "0";
                    if (auto num = dynamic_cast<NumberNode*>(msb.get())) idx_str = std::to_string(num->aval);
                    else if (auto id = dynamic_cast<IdentifierNode*>(msb.get())) idx_str = id->name;
                    std::string path = name + "[" + idx_str + "]";
                    auto parsed = parse_call_argument_list();
                    std::unique_ptr<ExpressionNode> with_expr = nullptr;
                    if (match(TokenType::TOKEN_WITH)) {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                        with_expr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                    }
                    std::unique_ptr<ExpressionNode> call_res = std::make_unique<MethodCallNode>(path, mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                    while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string sub_mem = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                            auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                            member_node->index_expr = std::move(call_res);
                            call_res = std::move(member_node);
                        } else if (match(TokenType::TOKEN_LBRACKET)) {
                            auto msb = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                auto lsb = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                auto width = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                                node->is_plus_colon = true;
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                auto width = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                                node->is_minus_colon = true;
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            } else {
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                                auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                                node->index_expr = std::move(call_res);
                                call_res = std::move(node);
                            }
                        }
                    }
                    return call_res;
                } else if (match(TokenType::TOKEN_WITH)) {
                    std::string idx_str = "0";
                    if (auto num = dynamic_cast<NumberNode*>(msb.get())) idx_str = std::to_string(num->aval);
                    else if (auto id = dynamic_cast<IdentifierNode*>(msb.get())) idx_str = id->name;
                    std::string path = name + "[" + idx_str + "]";
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                    auto with_expr = parse_expression();
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                    return std::make_unique<MethodCallNode>(path, mem, std::vector<std::unique_ptr<ExpressionNode>>(), std::move(with_expr));
                }
                auto ma = std::make_unique<MemberAccessNode>(name, mem);
                ma->index_expr = std::move(msb);
                if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb_sub = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb_sub = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        ma->member_msb_expr = std::move(msb_sub);
                        ma->member_lsb_expr = std::move(lsb_sub);
                        ma->has_member_select = true;
                        ma->is_part_select = true;
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto w_sub = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        ma->member_msb_expr = std::move(msb_sub);
                        ma->member_lsb_expr = std::move(w_sub);
                        ma->has_member_select = true;
                        ma->is_part_select = true;
                        ma->is_plus_colon = true;
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto w_sub = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        ma->member_msb_expr = std::move(msb_sub);
                        ma->member_lsb_expr = std::move(w_sub);
                        ma->has_member_select = true;
                        ma->is_part_select = true;
                        ma->is_minus_colon = true;
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                        ma->member_msb_expr = std::move(msb_sub);
                        ma->has_member_select = true;
                    }
                }
                std::unique_ptr<ExpressionNode> expr_res = std::move(ma);
                while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                    if (match(TokenType::TOKEN_DOT)) {
                        std::string sub_mem = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                        if (sub_mem == "randomize") {
                            if (match(TokenType::TOKEN_LPAREN)) {
                                while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                            }
                            std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                            if (match(TokenType::TOKEN_WITH)) {
                                inline_constraints = parse_inline_constraint_block();
                            }
                            expr_res = std::make_unique<RandomizeCallNode>(std::move(expr_res), std::move(inline_constraints));
                        } else if (match(TokenType::TOKEN_LPAREN)) {
                            auto parsed = parse_call_argument_list();
                            std::unique_ptr<ExpressionNode> with_expr = nullptr;
                            if (match(TokenType::TOKEN_WITH)) {
                                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                                with_expr = parse_expression();
                                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                            }
                            auto call_res = std::make_unique<MethodCallNode>("", sub_mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                            call_res->target_expr = std::move(expr_res);
                            expr_res = std::move(call_res);
                        } else {
                            auto member_node = std::make_unique<MemberAccessNode>("", sub_mem);
                            member_node->index_expr = std::move(expr_res);
                            expr_res = std::move(member_node);
                        }
                    } else if (match(TokenType::TOKEN_LBRACKET)) {
                        auto msb = parse_expression();
                        if (match(TokenType::TOKEN_COLON)) {
                            auto lsb = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                            node->index_expr = std::move(expr_res);
                            expr_res = std::move(node);
                        } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                            auto width = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                            node->is_plus_colon = true;
                            node->index_expr = std::move(expr_res);
                            expr_res = std::move(node);
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            auto width = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                            node->is_minus_colon = true;
                            node->index_expr = std::move(expr_res);
                            expr_res = std::move(node);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index");
                            auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                            node->index_expr = std::move(expr_res);
                            expr_res = std::move(node);
                        }
                    }
                }
                return expr_res;
            }
            auto idx_node = std::make_unique<IndexSelectNode>(name, std::move(msb));
            if (match(TokenType::TOKEN_LBRACKET)) {
                idx_node->has_bit_select = true;
                idx_node->bit_msb_expr = parse_expression();
                if (match(TokenType::TOKEN_PLUS_COLON)) {
                    idx_node->bit_lsb_expr = parse_expression();
                    idx_node->is_plus_colon = true;
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    idx_node->bit_lsb_expr = parse_expression();
                    idx_node->is_minus_colon = true;
                } else if (match(TokenType::TOKEN_COLON)) {
                    idx_node->bit_lsb_expr = parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select range");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto extra = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_plus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto w = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                        part_node->is_minus_colon = true;
                        idx_node->extra_indices.push_back(std::move(part_node));
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        idx_node->extra_indices.push_back(std::move(extra));
                    }
                }
            }
            std::unique_ptr<ExpressionNode> res_expr = std::move(idx_node);
            while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string mem = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '.'");
                    if (mem == "randomize") {
                        if (match(TokenType::TOKEN_LPAREN)) {
                            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing randomize arguments");
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> inline_constraints;
                        if (match(TokenType::TOKEN_WITH)) {
                            inline_constraints = parse_inline_constraint_block();
                        }
                        res_expr = std::make_unique<RandomizeCallNode>(std::move(res_expr), std::move(inline_constraints));
                    } else if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed = parse_call_argument_list();
                        std::unique_ptr<ExpressionNode> with_expr = nullptr;
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            with_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
                        }
                        auto call_res = std::make_unique<MethodCallNode>("", mem, std::move(parsed.args), std::move(with_expr), std::move(parsed.arg_names));
                        call_res->target_expr = std::move(res_expr);
                        res_expr = std::move(call_res);
                    } else {
                        auto member_node = std::make_unique<MemberAccessNode>("", mem);
                        member_node->index_expr = std::move(res_expr);
                        res_expr = std::move(member_node);
                    }
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(lsb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_plus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        auto width = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb), std::move(width));
                        node->is_minus_colon = true;
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index select");
                        auto node = std::make_unique<IndexSelectNode>("", std::move(msb));
                        node->index_expr = std::move(res_expr);
                        res_expr = std::move(node);
                    }
                }
            }
            return res_expr;
        }

        if (current_parsing_module) {
            std::unordered_set<std::string> checked_pkgs;
            int found_pkg_cnt = 0;
            for (const auto& pkg_name : current_parsing_module->wildcard_imports) {
                if (!checked_pkgs.insert(pkg_name).second) continue;
                auto pit = global_packages.find(pkg_name);
                if (pit != global_packages.end()) {
                    if (pit->second->param_constants.count(name) ||
                        pit->second->enum_constant_map.count(name) ||
                        pit->second->function_map.count(name) ||
                        pit->second->task_map.count(name) ||
                        pit->second->class_map.count(name) ||
                        std::find(pit->second->events.begin(), pit->second->events.end(), name) != pit->second->events.end() ||
                        pit->second->simple_typedefs.count(name) ||
                        pit->second->enum_typedefs.count(name) ||
                        pit->second->struct_typedefs.count(name)) {
                        found_pkg_cnt++;
                    }
                }
            }
            if (found_pkg_cnt > 1) {
                throw std::runtime_error("Ambiguous reference to '" + name + "' from multiple wildcard imports per IEEE 1800-2023 section 26.3");
            }
            if (found_pkg_cnt == 1) {
                current_parsing_module->referenced_wildcard_symbols.insert(name);
            }
        }

        return std::make_unique<IdentifierNode>(name);
    }

    if (match(TokenType::TOKEN_LPAREN)) {
        auto expr = parse_sequence_expression();
        if (is_assignment_operator(current.type)) {
            expr = parse_assignment_in_parens(std::move(expr));
        }
        if (match(TokenType::TOKEN_COMMA)) {
            std::vector<SequenceMatchAction> assigns;
            do {
                if (current.type == TokenType::TOKEN_DISPLAY || current.type == TokenType::TOKEN_FINISH || current.type == TokenType::TOKEN_STOP) {
                    std::string task_name = current.text;
                    advance();
                    std::vector<std::unique_ptr<ExpressionNode>> args;
                    if (match(TokenType::TOKEN_LPAREN)) {
                        if (current.type != TokenType::TOKEN_RPAREN) {
                            while (true) {
                                args.push_back(parse_expression());
                                if (match(TokenType::TOKEN_COMMA)) continue;
                                break;
                            }
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing system task arguments");
                    }
                    assigns.push_back(SequenceMatchAction(true, task_name, std::make_unique<FunctionCallNode>(task_name, std::move(args))));
                } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    std::string name = current.text;
                    advance();
                    if (match(TokenType::TOKEN_COLON_COLON)) {
                        std::string member = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected member identifier after '::'");
                        name = name + "::" + member;
                    }
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        auto assign_expr = parse_expression();
                        assigns.push_back(SequenceMatchAction(false, name, std::move(assign_expr)));
                    } else if (match(TokenType::TOKEN_PLUS_EQUAL)) {
                        auto rhs = parse_expression();
                        auto add_expr = std::make_unique<BinaryOpNode>("+", std::make_unique<IdentifierNode>(name), std::move(rhs));
                        assigns.push_back(SequenceMatchAction(false, name, std::move(add_expr)));
                    } else if (match(TokenType::TOKEN_MINUS_EQUAL)) {
                        auto rhs = parse_expression();
                        auto sub_expr = std::make_unique<BinaryOpNode>("-", std::make_unique<IdentifierNode>(name), std::move(rhs));
                        assigns.push_back(SequenceMatchAction(false, name, std::move(sub_expr)));
                    } else if (match(TokenType::TOKEN_LPAREN)) {
                        std::vector<std::unique_ptr<ExpressionNode>> args;
                        if (current.type != TokenType::TOKEN_RPAREN) {
                            while (true) {
                                args.push_back(parse_expression());
                                if (match(TokenType::TOKEN_COMMA)) continue;
                                break;
                            }
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing subroutine arguments");
                        assigns.push_back(SequenceMatchAction(true, name, std::make_unique<FunctionCallNode>(name, std::move(args))));
                    } else {
                        // Subroutine call without parentheses (e.g. `foo`)
                        assigns.push_back(SequenceMatchAction(true, name, std::make_unique<FunctionCallNode>(name, std::vector<std::unique_ptr<ExpressionNode>>{})));
                    }
                } else {
                    throw std::runtime_error("Expected variable assignment or subroutine call in sequence match item");
                }
            } while (match(TokenType::TOKEN_COMMA));
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parenthesized match expression");
            return std::make_unique<SequenceMatchItemNode>(std::move(expr), std::move(assigns));
        }
        if (current.type == TokenType::TOKEN_OVERLAP_IMP || current.type == TokenType::TOKEN_NON_OVERLAP_IMP) {
            std::string imp_op = current.text;
            advance();
            auto rhs = parse_sequence_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parenthesized property expression");
            return std::make_unique<BinaryOpNode>(imp_op, std::move(expr), std::move(rhs));
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parenthesized expression");
        if (match(TokenType::TOKEN_APOSTROPHE)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in size cast expression");
            int64_t sz = 0;
            bool is_explicit_literal = false;
            if (auto num = dynamic_cast<NumberNode*>(expr.get())) {
                is_explicit_literal = true;
                if (num->width <= 32) {
                    sz = static_cast<int64_t>(static_cast<int32_t>(num->aval));
                } else {
                    sz = static_cast<int64_t>(num->aval);
                }
            } else if (auto un = dynamic_cast<UnaryOpNode*>(expr.get())) {
                if (un->op == "-") {
                    if (auto un_num = dynamic_cast<NumberNode*>(un->operand.get())) {
                        is_explicit_literal = true;
                        sz = -static_cast<int64_t>(un_num->aval);
                    } else {
                        sz = -1;
                    }
                }
            } else {
                try {
                    sz = static_cast<int64_t>(eval_const_expr(expr.get()));
                } catch (...) {
                    sz = 0;
                }
            }
            if (is_explicit_literal && sz <= 0) {
                throw std::runtime_error("[CAS-DTINPCIL] Size cast bit width must be positive integer (got " + std::to_string(sz) + ") per IEEE 1800-2023 section 6.24.1");
            }
            auto cast_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing size cast expression");
            auto cast_node = std::make_unique<StaticCastExprNode>(sz > 0 ? static_cast<uint32_t>(sz) : 32, std::move(cast_expr));
            cast_node->size_expr = std::move(expr);
            return cast_node;
        }
        return expr;
    }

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
            return std::make_unique<StreamingConcatNode>(dir, std::move(slice_sz), std::move(items));
        }

        if (match(TokenType::TOKEN_RBRACE)) {
            return std::make_unique<ConcatNode>(std::vector<std::unique_ptr<ExpressionNode>>());
        }

        auto first_expr = parse_expression();

        if (match(TokenType::TOKEN_LBRACE)) {
            auto inner_first = parse_expression();
            std::unique_ptr<ExpressionNode> target;
            if (match(TokenType::TOKEN_COMMA)) {
                std::vector<std::unique_ptr<ExpressionNode>> concat_elems;
                concat_elems.push_back(std::move(inner_first));
                do {
                    concat_elems.push_back(parse_expression());
                } while (match(TokenType::TOKEN_COMMA));
                target = std::make_unique<ConcatNode>(std::move(concat_elems));
            } else {
                target = std::move(inner_first);
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing inner replication target");
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing replication expression");
            return std::make_unique<ReplicateNode>(std::move(first_expr), std::move(target));
        }

        std::vector<std::unique_ptr<ExpressionNode>> elements;
        elements.push_back(std::move(first_expr));

        while (match(TokenType::TOKEN_COMMA)) {
            elements.push_back(parse_expression());
        }

        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing concatenation expression");
        auto cat_node = std::make_unique<ConcatNode>(std::move(elements));
        if (match(TokenType::TOKEN_LBRACKET)) {
            cat_node->has_select = true;
            cat_node->msb_expr = parse_expression();
            if (match(TokenType::TOKEN_COLON)) {
                cat_node->lsb_expr = parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in bit select");
        }
        return cat_node;
    }

    if (match(TokenType::TOKEN_DOLLAR)) {
        return std::make_unique<IdentifierNode>("__CAS_QUEUE_DOLLAR__");
    }

    if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
        current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_INTEGER ||
        current.type == TokenType::TOKEN_REAL || current.type == TokenType::TOKEN_SHORTREAL ||
        current.type == TokenType::TOKEN_STRING || current.type == TokenType::TOKEN_CHANDLE ||
        (current.type == TokenType::TOKEN_IDENTIFIER &&
         (current.text == "int" || current.text == "byte" || current.text == "shortint" ||
          current.text == "longint" || current.text == "real" || current.text == "shortreal" ||
          current.text == "string" || current.text == "chandle"))) {
        std::string dt_name = current.text;
        advance();
        while (match(TokenType::TOKEN_COLON_COLON) || match(TokenType::TOKEN_DOT)) {
            dt_name += "." + current.text;
            if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
        }
        if (match(TokenType::TOKEN_LBRACKET)) {
            dt_name += "[";
            parse_expression();
            if (match(TokenType::TOKEN_COLON)) {
                parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in data type range");
            dt_name += "]";
        }
        if (match(TokenType::TOKEN_APOSTROPHE)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in cast expression");
            auto cexpr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing cast expression");
            auto node = std::make_unique<StaticCastExprNode>(32, std::move(cexpr));
            node->target_type_name = dt_name;
            return node;
        }
        return std::make_unique<IdentifierNode>(dt_name);
    }

    if (match(TokenType::TOKEN_1STEP)) {
        return std::make_unique<NumberNode>(1ULL, 64, false, true);
    }

    std::string loc = current.filename.empty() 
        ? ("line " + std::to_string(current.line)) 
        : (current.filename + ":" + std::to_string(current.line));
    throw std::runtime_error(loc + ": error: Unexpected expression token '" + current.text + "'");
}

