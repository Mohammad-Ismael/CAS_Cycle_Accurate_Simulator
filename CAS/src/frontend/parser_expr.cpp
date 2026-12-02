#include "../../include/frontend/parser.hpp"
#include <stdexcept>

bool Parser::is_assignment_operator(TokenType type) const {
    return type == TokenType::TOKEN_EQUAL ||
           type == TokenType::TOKEN_PLUS_EQUAL ||
           type == TokenType::TOKEN_MINUS_EQUAL ||
           type == TokenType::TOKEN_STAR_EQUAL ||
           type == TokenType::TOKEN_SLASH_EQUAL ||
           type == TokenType::TOKEN_PERCENT_EQUAL ||
           type == TokenType::TOKEN_AND_EQUAL ||
           type == TokenType::TOKEN_OR_EQUAL ||
           type == TokenType::TOKEN_XOR_EQUAL ||
           type == TokenType::TOKEN_SHL_EQUAL ||
           type == TokenType::TOKEN_SHR_EQUAL ||
           type == TokenType::TOKEN_ASHL_EQUAL ||
           type == TokenType::TOKEN_ASHR_EQUAL;
}

std::unique_ptr<ExpressionNode> Parser::parse_assignment_in_parens(std::unique_ptr<ExpressionNode> lhs) {
    if (is_assignment_operator(current.type)) {
        std::string op = current.text;
        advance();
        auto rhs = parse_expression();
        if (is_assignment_operator(current.type)) {
            rhs = parse_assignment_in_parens(std::move(rhs));
        }
        return std::make_unique<AssignExprNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_unary() {
    // 0. Prefix ++ and --
    if (current.type == TokenType::TOKEN_PLUS_PLUS || current.type == TokenType::TOKEN_MINUS_MINUS) {
        std::string op = current.text;
        advance();
        auto operand = parse_unary();
        return std::make_unique<IncDecExprNode>(op, true, std::move(operand));
    }

    // 1. Two-character composite unary reduction: ~&, ~|, ~^
    if (current.type == TokenType::TOKEN_TILDE) {
        advance();
        if (current.type == TokenType::TOKEN_AND) {
            advance();
            return std::make_unique<UnaryOpNode>("~&", parse_unary());
        }
        if (current.type == TokenType::TOKEN_OR_BIT) {
            advance();
            return std::make_unique<UnaryOpNode>("~|", parse_unary());
        }
        if (current.type == TokenType::TOKEN_XOR) {
            advance();
            return std::make_unique<UnaryOpNode>("~^", parse_unary());
        }
        return std::make_unique<UnaryOpNode>("~", parse_unary());
    }

    // 2. Two-character composite unary reduction: ^~
    if (current.type == TokenType::TOKEN_XOR) {
        advance();
        if (current.type == TokenType::TOKEN_TILDE) {
            advance();
            return std::make_unique<UnaryOpNode>("^~", parse_unary());
        }
        return std::make_unique<UnaryOpNode>("^", parse_unary());
    }

    // 3. Single-character unary reductions and prefix operators: &, |, !, +, -
    if (current.type == TokenType::TOKEN_AND        ||
        current.type == TokenType::TOKEN_OR_BIT    ||
        current.type == TokenType::TOKEN_NOT       ||
        current.type == TokenType::TOKEN_GATE_NOT  ||
        current.type == TokenType::TOKEN_PLUS      ||
        current.type == TokenType::TOKEN_MINUS) {
        
        std::string op = current.text;
        if (op == "not") op = "!";
        advance();

        if (op == "-" && current.type == TokenType::TOKEN_NUMBER) {
            if (current.is_real) {
                double r = -current.real_val;
                advance();
                return std::make_unique<NumberNode>(r);
            }
            uint64_t a = current.num_val;
            uint64_t b = current.bval;
            uint32_t w = current.width;
            auto wide_a = current.wide_aval;
            auto wide_b = current.wide_bval;
            advance();
            if (match(TokenType::TOKEN_APOSTROPHE)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' in size cast expression");
                throw std::runtime_error("[CAS-DTINPCIL] Size cast bit width must be positive integer (got -" + std::to_string(a) + ") per IEEE 1800-2023 section 6.24.1");
            }
            if (w <= 64) {
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                uint64_t neg_a = (~a + 1) & mask;
                return std::make_unique<NumberNode>(neg_a, b, w, true);
            }
            auto num = std::make_unique<NumberNode>(0ULL, w, false, true);
            num->bval = b;
            size_t nwords = (w + 63) / 64;
            num->wide_aval.assign(nwords, 0ULL);
            num->wide_bval = wide_b;
            if (num->wide_bval.size() < nwords) num->wide_bval.resize(nwords, 0ULL);
            uint64_t carry = 1;
            for (size_t i = 0; i < nwords; ++i) {
                uint64_t cur = (i < wide_a.size()) ? wide_a[i] : ((i == 0) ? a : 0ULL);
                uint64_t inv = ~cur;
                uint64_t sum = inv + carry;
                carry = (sum < inv || (carry && inv == ~0ULL)) ? 1 : 0;
                num->wide_aval[i] = sum;
            }
            uint32_t rem = w % 64;
            if (rem != 0 && !num->wide_aval.empty()) {
                uint64_t mask = (1ULL << rem) - 1;
                num->wide_aval.back() &= mask;
            }
            num->aval = num->wide_aval.empty() ? 0 : num->wide_aval[0];
            return num;
        }

        return std::make_unique<UnaryOpNode>(op, parse_unary());
    }

    auto expr = parse_primary();
    while (current.type == TokenType::TOKEN_PLUS_PLUS || current.type == TokenType::TOKEN_MINUS_MINUS) {
        std::string op = current.text;
        advance();
        expr = std::make_unique<IncDecExprNode>(op, false, std::move(expr));
    }
    if (current.type == TokenType::TOKEN_APOSTROPHE && peek_token().type == TokenType::TOKEN_LPAREN) {
        advance(); // consume '''
        advance(); // consume '('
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

std::unique_ptr<ExpressionNode> Parser::parse_power() {
    auto lhs = parse_unary();
    if (match(TokenType::TOKEN_POWER)) {
        auto rhs = parse_power();
        return std::make_unique<BinaryOpNode>("**", std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_multiplicative() {
    auto lhs = parse_power();

    while (current.type == TokenType::TOKEN_STAR || current.type == TokenType::TOKEN_SLASH || current.type == TokenType::TOKEN_PERCENT) {
        std::string op = current.text;
        advance();
        auto rhs = parse_power();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_additive() {
    auto lhs = parse_multiplicative();

    while (current.type == TokenType::TOKEN_PLUS || current.type == TokenType::TOKEN_MINUS) {
        std::string op = current.text;
        advance();
        auto rhs = parse_multiplicative();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_shift() {
    auto lhs = parse_additive();

    while (current.type == TokenType::TOKEN_SHL || current.type == TokenType::TOKEN_SHR || current.type == TokenType::TOKEN_ASHR) {
        std::string op = current.text;
        advance();
        auto rhs = parse_additive();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_relational() {
    auto lhs = parse_shift();

    while (current.type == TokenType::TOKEN_LT || current.type == TokenType::TOKEN_LE ||
           current.type == TokenType::TOKEN_GT || current.type == TokenType::TOKEN_GE ||
           current.type == TokenType::TOKEN_INSIDE || current.type == TokenType::TOKEN_MATCHES ||
           (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "matches")) {
        if (current.type == TokenType::TOKEN_MATCHES || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "matches")) {
            advance();
            std::unique_ptr<ExpressionNode> pat = nullptr;
            if (match(TokenType::TOKEN_TAGGED)) {
                std::string tag_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after 'tagged'");
                std::unique_ptr<ExpressionNode> pat_val = nullptr;
                if (current.type == TokenType::TOKEN_APOSTROPHE || current.type == TokenType::TOKEN_LBRACE ||
                    (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_QUESTION && current.type != TokenType::TOKEN_SEMICOLON)) {
                    pat_val = parse_expression();
                }
                pat = std::make_unique<TaggedUnionExprNode>(tag_name, std::move(pat_val));
            } else {
                pat = parse_shift();
            }
            lhs = std::make_unique<BinaryOpNode>("matches", std::move(lhs), std::move(pat));
        } else if (current.type == TokenType::TOKEN_INSIDE) {
            advance();
            if (!match(TokenType::TOKEN_LBRACE)) {
                throw std::runtime_error("[CAS-DTINPCIL] Expected '{' opening inside open range list per IEEE 1800-2023 section 11.4.13");
            }
            std::vector<InsideRange> ranges;
            while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                if (match(TokenType::TOKEN_LBRACKET)) {
                    auto lo = parse_expression();
                    if (!match(TokenType::TOKEN_COLON)) {
                        throw std::runtime_error("[CAS-DTINPCIL] Inside operator bounded range item lacks valid colon syntax per IEEE 1800-2023 section 11.4.13");
                    }
                    auto hi = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in inside range");
                    ranges.emplace_back(std::move(lo), std::move(hi));
                } else {
                    auto single = parse_expression();
                    ranges.emplace_back(std::move(single), nullptr);
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing inside range list");
            if (ranges.empty()) {
                throw std::runtime_error("[CAS-DTINPCIL] Inside operator open range list cannot be empty per IEEE 1800-2023 section 11.4.13");
            }
            lhs = std::make_unique<InsideNode>(std::move(lhs), std::move(ranges));
        } else {
            std::string op = current.text;
            advance();
            auto rhs = parse_shift();
            if (dynamic_cast<TypeOpNode*>(lhs.get()) || dynamic_cast<TypeOpNode*>(rhs.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Relational operator '" + op + "' is invalid between type() references per IEEE 1800-2023 section 6.23");
            }
            lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
        }
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_equality() {
    auto lhs = parse_relational();

    while (current.type == TokenType::TOKEN_EQ       || current.type == TokenType::TOKEN_NEQ ||
           current.type == TokenType::TOKEN_CASE_EQ  || current.type == TokenType::TOKEN_CASE_NEQ ||
           current.type == TokenType::TOKEN_WILD_EQ  || current.type == TokenType::TOKEN_WILD_NEQ) {
        std::string op = current.text;
        advance();
        auto rhs = parse_relational();

        bool l_is_type = (dynamic_cast<TypeOpNode*>(lhs.get()) != nullptr);
        bool r_is_type = (dynamic_cast<TypeOpNode*>(rhs.get()) != nullptr);
        if (l_is_type || r_is_type) {
            if (!l_is_type || !r_is_type) {
                throw std::runtime_error("[CAS-DTINPCIL] Both operands of type comparison must be type() references per IEEE 1800-2023 section 6.23");
            }
            auto l_top = dynamic_cast<TypeOpNode*>(lhs.get());
            auto r_top = dynamic_cast<TypeOpNode*>(rhs.get());
            std::string l_t = resolve_type_from_type_op(l_top);
            std::string r_t = resolve_type_from_type_op(r_top);
            if (!l_t.empty() && !r_t.empty()) {
                bool match = (l_t == r_t);
                bool res = (op == "==" || op == "===") ? match : !match;
                lhs = std::make_unique<NumberNode>(res ? 1 : 0, 1);
                continue;
            }
        }
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_bitwise_and() {
    auto lhs = parse_equality();

    while (current.type == TokenType::TOKEN_AND) {
        std::string op = current.text;
        advance();
        auto rhs = parse_equality();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_bitwise_xor() {
    auto lhs = parse_bitwise_and();

    while (true) {
        if (current.type == TokenType::TOKEN_XOR && peek_token().type == TokenType::TOKEN_TILDE) {
            advance(); // consume '^'
            advance(); // consume '~'
            auto rhs = parse_bitwise_and();
            lhs = std::make_unique<BinaryOpNode>("^~", std::move(lhs), std::move(rhs));
        } else if (current.type == TokenType::TOKEN_TILDE && peek_token().type == TokenType::TOKEN_XOR) {
            advance(); // consume '~'
            advance(); // consume '^'
            auto rhs = parse_bitwise_and();
            lhs = std::make_unique<BinaryOpNode>("~^", std::move(lhs), std::move(rhs));
        } else if (current.type == TokenType::TOKEN_XOR) {
            std::string op = current.text;
            advance();
            auto rhs = parse_bitwise_and();
            lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
        } else {
            break;
        }
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_bitwise_or() {
    auto lhs = parse_bitwise_xor();

    while (current.type == TokenType::TOKEN_OR_BIT) {
        std::string op = current.text;
        advance();
        auto rhs = parse_bitwise_xor();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_logical_and() {
    auto lhs = parse_bitwise_or();

    while (current.type == TokenType::TOKEN_LOGICAL_AND) {
        std::string op = current.text;
        advance();
        auto rhs = parse_bitwise_or();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_logical_or() {
    auto lhs = parse_logical_and();

    while (current.type == TokenType::TOKEN_LOGICAL_OR) {
        std::string op = current.text;
        advance();
        auto rhs = parse_logical_and();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_logical_implies_equiv() {
    auto lhs = parse_logical_or();

    while (current.type == TokenType::TOKEN_TRIGGER || current.type == TokenType::TOKEN_EQUIV) {
        if (current.type == TokenType::TOKEN_TRIGGER) {
            TokenType nxt = peek_token().type;
            if (nxt == TokenType::TOKEN_LBRACE || nxt == TokenType::TOKEN_IF ||
                nxt == TokenType::TOKEN_FOREACH || nxt == TokenType::TOKEN_UNIQUE ||
                nxt == TokenType::TOKEN_SOFT || nxt == TokenType::TOKEN_DISABLE) {
                // In constraint contexts, '-> {' or '-> if' or '-> foreach' is a constraint block / statement, not a binary expression
                break;
            }
        }
        std::string op = current.text;
        advance();
        auto rhs = parse_logical_or();
        lhs = std::make_unique<BinaryOpNode>(op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

std::unique_ptr<ExpressionNode> Parser::parse_expression() {
    auto cond = parse_logical_implies_equiv();

    if (match(TokenType::TOKEN_QUESTION)) {
        auto true_expr = parse_expression();
        expect(TokenType::TOKEN_COLON, "Expected ':' in ternary conditional expression");
        auto false_expr = parse_expression();
        return std::make_unique<TernaryOpNode>(std::move(cond), std::move(true_expr), std::move(false_expr));
    }
    return cond;
}

