#include "../../include/frontend/parser.hpp"
#include <stdexcept>
#include <functional>
#include <cmath>

std::unique_ptr<StatementNode> Parser::parse_if_statement(DecisionModifier mod, std::string mod_file, size_t mod_line) {
    std::string origin_file = current.filename;
    size_t origin_line = current.line;
    expect(TokenType::TOKEN_IF, "Expected 'if'");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if'");
    auto cond = parse_expression();
    expect(TokenType::TOKEN_RPAREN, "Expected ')' after 'if' condition");

    if (in_randsequence_depth > 0) {
        if (auto id = dynamic_cast<IdentifierNode*>(cond.get())) {
            if (!is_declared_variable(id->name)) {
                throw std::runtime_error("Variable '" + id->name + "' not declared in randsequence per IEEE 1800-2023 18.17");
            }
        }
    }

    auto if_node = std::make_unique<IfStatementNode>(std::move(cond));
    if_node->modifier = mod;
    if_node->src_file = (mod != DecisionModifier::NONE && !mod_file.empty()) ? mod_file : origin_file;
    if_node->src_line = (mod != DecisionModifier::NONE && mod_line != 0) ? mod_line : origin_line;
    if_node->then_branch = parse_statement_or_block();

    if (match(TokenType::TOKEN_ELSE)) {
        if_node->else_branch = parse_statement_or_block();
    }
    return if_node;
}

std::unique_ptr<StatementNode> Parser::parse_case_statement(DecisionModifier mod, std::string mod_file, size_t mod_line) {
    TokenType case_tok = current.type;
    std::string origin_file = current.filename;
    size_t origin_line = current.line;
    advance();
    CaseType ct = CaseType::CASE;
    if (case_tok == TokenType::TOKEN_CASEZ) ct = CaseType::CASEZ;
    else if (case_tok == TokenType::TOKEN_CASEX) ct = CaseType::CASEX;

    expect(TokenType::TOKEN_LPAREN, "Expected '(' after case keyword");
    auto sel = parse_expression();
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing case selector");

    if (match(TokenType::TOKEN_INSIDE)) {
        ct = CaseType::CASE_INSIDE;
    } else if (match(TokenType::TOKEN_MATCHES)) {
        ct = CaseType::CASE_MATCHES;
    }

    auto case_node = std::make_unique<CaseStatementNode>(std::move(sel), ct);
    case_node->modifier = mod;
    case_node->src_file = (mod != DecisionModifier::NONE && !mod_file.empty()) ? mod_file : origin_file;
    case_node->src_line = (mod != DecisionModifier::NONE && mod_line != 0) ? mod_line : origin_line;

    while (current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
        CaseItem item;
        if (match(TokenType::TOKEN_DEFAULT)) {
            item.is_default = true;
            match(TokenType::TOKEN_COLON);
        } else {
            while (true) {
                if (ct == CaseType::CASE_INSIDE && match(TokenType::TOKEN_LBRACKET)) {
                    auto low = parse_expression();
                    expect(TokenType::TOKEN_COLON, "Expected ':' in case inside range");
                    auto high = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in case inside range");
                    item.range_exprs.push_back({std::move(low), std::move(high)});
                } else if (ct == CaseType::CASE_MATCHES && match(TokenType::TOKEN_TAGGED)) {
                    std::string tag_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after 'tagged'");
                    std::unique_ptr<ExpressionNode> pat_val = nullptr;
                    if (current.type == TokenType::TOKEN_APOSTROPHE || current.type == TokenType::TOKEN_LBRACE || (current.type != TokenType::TOKEN_COLON && current.type != TokenType::TOKEN_COMMA)) {
                        pat_val = parse_expression();
                    }
                    item.match_exprs.push_back(std::make_unique<TaggedUnionExprNode>(tag_name, std::move(pat_val)));
                } else {
                    auto expr = parse_expression();
                    if (!item.match_expr) {
                        item.match_expr = expr->clone();
                    }
                    item.match_exprs.push_back(std::move(expr));
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_COLON, "Expected ':' after case match expression");
        }
        item.statements = parse_statement_or_block();
        case_node->items.push_back(std::move(item));
    }

    expect(TokenType::TOKEN_ENDCASE, "Expected 'endcase'");
    return case_node;
}

std::vector<std::unique_ptr<StatementNode>> Parser::parse_statement_or_block() {
    std::vector<std::unique_ptr<StatementNode>> stmts;
    if (match(TokenType::TOKEN_BEGIN)) {
        std::string begin_name = "";
        if (match(TokenType::TOKEN_COLON)) {
            begin_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected block name after 'begin :'");
        }
        enter_scope();
        while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
            auto s = parse_statement();
            if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                for (auto& sub : blk->statements) {
                    stmts.push_back(std::move(sub));
                }
            } else {
                stmts.push_back(std::move(s));
            }
        }
        expect(TokenType::TOKEN_END, "Expected 'end' closing begin block");
        if (match(TokenType::TOKEN_COLON)) {
            std::string end_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected block name after 'end :'");
            if (!begin_name.empty() && end_name != begin_name) {
                throw std::runtime_error("Block end label '" + end_name + "' does not match begin label '" + begin_name + "'");
            }
        }
        match(TokenType::TOKEN_SEMICOLON);
        exit_scope();
        if (!begin_name.empty()) {
            auto wrapped = std::make_unique<BlockStatementNode>(std::move(stmts), begin_name);
            stmts.clear();
            stmts.push_back(std::move(wrapped));
        }
    } else {
        auto s = parse_statement();
        if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
            for (auto& sub : blk->statements) {
                stmts.push_back(std::move(sub));
            }
        } else {
            stmts.push_back(std::move(s));
        }
    }
    return stmts;
}

std::unique_ptr<ProcessNode> Parser::parse_always_ff() {
    expect(TokenType::TOKEN_AT, "Expected '@' after always_ff");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' in sensitivity list");

    auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
    proc->is_always_ff = true;

    while (true) {
        EdgeType edge = EdgeType::LEVEL;
        if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
        else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;

        int paren_count = 0;
        while (match(TokenType::TOKEN_LPAREN)) paren_count++;

        if (current.type == TokenType::TOKEN_NOT || current.type == TokenType::TOKEN_TILDE ||
            current.type == TokenType::TOKEN_AND || current.type == TokenType::TOKEN_OR_BIT) {
            advance();
        }

        std::string sig = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal name in sensitivity list");
        while (match(TokenType::TOKEN_DOT)) {
            sig += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sensitivity list");
        }
        while (match(TokenType::TOKEN_LBRACKET)) {
            parse_expression();
            if (match(TokenType::TOKEN_COLON)) parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in sensitivity list select");
        }
        while (paren_count > 0 && match(TokenType::TOKEN_RPAREN)) paren_count--;
        proc->sensitivity_list.push_back({edge, sig});

        if (match(TokenType::TOKEN_OR) || match(TokenType::TOKEN_GATE_OR) || match(TokenType::TOKEN_COMMA)) continue;
        break;
    }

    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
    proc->body = parse_statement_or_block();
    return proc;
}

ParsedCallArgs Parser::parse_call_argument_list() {
    ParsedCallArgs result;
    if (match(TokenType::TOKEN_RPAREN)) {
        return result;
    }

    bool seen_named = false;
    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
        if (match(TokenType::TOKEN_DOT)) {
            // IEEE Std 1800-2023 §13.5.1: Named argument .name( [expr] )
            seen_named = true;
            std::string port_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected argument name after '.' in named argument call");
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after argument name in named argument call");
            std::unique_ptr<ExpressionNode> arg_expr = nullptr;
            if (current.type != TokenType::TOKEN_RPAREN) {
                arg_expr = parse_expression();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing named argument");
            result.args.push_back(std::move(arg_expr));
            result.arg_names.push_back(port_name);
        } else if (current.type == TokenType::TOKEN_COMMA) {
            // IEEE Std 1800-2023 §13.5.3: Empty positional argument slot
            if (seen_named) {
                throw std::runtime_error("[CAS-DTINPCIL] Positional argument cannot follow named argument in subroutine call per IEEE 1800-2023 section 13.5.1");
            }
            result.args.push_back(nullptr);
            result.arg_names.push_back("");
        } else {
            // Positional argument expression
            if (seen_named) {
                throw std::runtime_error("[CAS-DTINPCIL] Positional argument cannot follow named argument in subroutine call per IEEE 1800-2023 section 13.5.1");
            }
            result.args.push_back(parse_expression());
            result.arg_names.push_back("");
        }

        if (match(TokenType::TOKEN_COMMA)) {
            if (current.type == TokenType::TOKEN_RPAREN) {
                // Trailing comma before ')' -> empty slot
                if (seen_named) {
                    throw std::runtime_error("[CAS-DTINPCIL] Positional argument cannot follow named argument in subroutine call per IEEE 1800-2023 section 13.5.1");
                }
                result.args.push_back(nullptr);
                result.arg_names.push_back("");
                break;
            }
            continue;
        }
        break;
    }
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing subroutine argument list");
    return result;
}
