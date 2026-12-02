#include "../../include/frontend/parser.hpp"
#include <stdexcept>
#include <functional>
#include <cmath>

std::unique_ptr<StatementNode> Parser::parse_statement() {
    std::string stmt_label = "";
    while (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
        stmt_label = current.text;
        advance(); // consume ident
        advance(); // consume ':'
    }

    // Null statement (§12.3)
    if (match(TokenType::TOKEN_SEMICOLON)) {
        return std::make_unique<BlockStatementNode>(std::vector<std::unique_ptr<StatementNode>>());
    }

    // Diagnostic [CAS-DTINPCIL]: defparam inside procedural scopes
    if (current.type == TokenType::TOKEN_DEFPARAM) {
        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'defparam' statement is illegal inside procedural scope per IEEE 1800-2023 section 23.10.1");
    }

    // Diagnostic [CAS-DTINPCIL]: alias inside procedural scopes
    if (current.type == TokenType::TOKEN_ALIAS) {
        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'alias' construct is not permitted in procedural context per IEEE 1800-2023 section 10.6");
    }

    if (current.type == TokenType::TOKEN_LET) {
        auto let_decl = parse_let_declaration();
        if (let_decl) {
            if (current_parsing_module) {
                current_parsing_module->let_decl_map[let_decl->name] = let_decl;
                current_parsing_module->let_decls.push_back(let_decl);
            } else {
                global_let_decls[let_decl->name] = let_decl;
            }
            return std::make_unique<LetStatementNode>(let_decl);
        }
    }

    if (current.type == TokenType::TOKEN_TYPEDEF) {
        auto td = parse_typedef();
        if (td && current_parsing_module) {
            current_parsing_module->typedefs.push_back(std::move(td));
        }
        return std::make_unique<BlockStatementNode>(std::vector<std::unique_ptr<StatementNode>>());
    }

    if (current.type == TokenType::TOKEN_IMPORT) {
        if (peek_token().type == TokenType::TOKEN_STRING) {
            auto dpi = parse_dpi_import();
            if (dpi && current_parsing_module) {
                std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                current_parsing_module->dpi_imports.push_back(sdpi);
                current_parsing_module->dpi_import_map[sdpi->sv_name] = sdpi.get();
            }
            return std::make_unique<BlockStatementNode>(std::vector<std::unique_ptr<StatementNode>>());
        } else {
            advance(); // consume 'import'
            std::vector<std::pair<std::string, std::string>> imps;
            while (true) {
                std::string pkg_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected package name in import");
                expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after package name in import");
                if (match(TokenType::TOKEN_STAR)) {
                    imps.push_back({pkg_name, "*"});
                    if (current_parsing_module) current_parsing_module->wildcard_imports.push_back(pkg_name);
                } else {
                    std::string item_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected item name or '*' in import");
                    imps.push_back({pkg_name, item_name});
                    if (current_parsing_module) current_parsing_module->explicit_imports[item_name] = {pkg_name, item_name};
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after import declaration");
            return std::make_unique<ImportStatementNode>(std::move(imps));
        }
    }

    // Diagnostic [CAS-DTINPCIL]: gate or UDP primitive inside procedural scopes
    if (current.type == TokenType::TOKEN_GATE_AND || current.type == TokenType::TOKEN_GATE_OR ||
        current.type == TokenType::TOKEN_GATE_XOR || current.type == TokenType::TOKEN_GATE_NAND ||
        current.type == TokenType::TOKEN_GATE_NOR || current.type == TokenType::TOKEN_GATE_XNOR ||
        current.type == TokenType::TOKEN_GATE_NOT || current.type == TokenType::TOKEN_GATE_BUF ||
        current.type == TokenType::TOKEN_GATE_BUFIF0 || current.type == TokenType::TOKEN_GATE_BUFIF1 ||
        current.type == TokenType::TOKEN_GATE_NOTIF0 || current.type == TokenType::TOKEN_GATE_NOTIF1 ||
        current.type == TokenType::TOKEN_PRIMITIVE ||
        (current.type == TokenType::TOKEN_IDENTIFIER && Parser::global_udp_defs.find(current.text) != Parser::global_udp_defs.end())) {
        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: gate or primitive instantiation is not permitted inside procedural scope per IEEE 1800-2023 section 28 & 29");
    }

    // Diagnostic [CAS-DTINPCIL]: specify block inside procedural scopes
    if (current.type == TokenType::TOKEN_SPECIFY) {
        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside procedural scope per IEEE 1800-2023 section 32");
    }

    // Diagnostic [CAS-DTINPCIL]: timing check system tasks outside specify block
    if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
        current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: timing check system task '" + current.text + "' is not permitted outside specify block per IEEE 1800-2023 section 31.8 & 32.7");
    }

    // Decision Modifiers: unique, unique0, priority (§12.5)
    if (current.type == TokenType::TOKEN_UNIQUE ||
        current.type == TokenType::TOKEN_UNIQUE0 ||
        current.type == TokenType::TOKEN_PRIORITY) {
        DecisionModifier dec_mod = DecisionModifier::NONE;
        std::string mod_text = current.text;
        std::string mod_file = current.filename;
        size_t mod_line = current.line;
        if (match(TokenType::TOKEN_UNIQUE)) dec_mod = DecisionModifier::UNIQUE;
        else if (match(TokenType::TOKEN_UNIQUE0)) dec_mod = DecisionModifier::UNIQUE0;
        else if (match(TokenType::TOKEN_PRIORITY)) dec_mod = DecisionModifier::PRIORITY;

        if (current.type == TokenType::TOKEN_IF) {
            return parse_if_statement(dec_mod, mod_file, mod_line);
        } else if (current.type == TokenType::TOKEN_CASE ||
                   current.type == TokenType::TOKEN_CASEZ ||
                   current.type == TokenType::TOKEN_CASEX) {
            return parse_case_statement(dec_mod, mod_file, mod_line);
        } else {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '" + mod_text + "' modifier can only prefix an 'if' or 'case' statement per IEEE 1800-2023 section 12.5");
        }
    }

    // 0. Handle 'begin ... end' block statements
    if (match(TokenType::TOKEN_BEGIN)) {
        std::string begin_name = "";
        if (match(TokenType::TOKEN_COLON)) {
            begin_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected block name after 'begin :'");
        }
        enter_scope();
        std::vector<std::unique_ptr<StatementNode>> stmts;
        while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
            stmts.push_back(parse_statement());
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
        return std::make_unique<BlockStatementNode>(std::move(stmts), begin_name);
    }

    // Return Statement (§13.4.1)
    if (match(TokenType::TOKEN_RETURN)) {
        if (in_fork_depth > 0) {
            throw std::runtime_error("Return statement is not permitted inside a fork-join block per IEEE 1800-2023 9.3.3");
        }
        std::unique_ptr<ExpressionNode> ret_expr = nullptr;
        if (current.type != TokenType::TOKEN_SEMICOLON) {
            ret_expr = parse_expression();
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after return");
        if (current_parsing_function && (current_parsing_function->return_type_name == "void" || current_parsing_function->return_width == 0) && ret_expr != nullptr) {
            throw std::runtime_error("Void function cannot return an expression per IEEE 1800-2023 13.4.1");
        }
        if (current_parsing_function && dynamic_cast<NullNode*>(ret_expr.get())) {
            std::string rt = current_parsing_function->return_type_name;
            bool ok = (!rt.empty() && (is_class(rt) || is_forward_class(rt) || is_interface_type(rt) || rt == "chandle" || rt == "event"));
            if (!ok) {
                throw std::runtime_error("A non-class function cannot return 'null' per IEEE 1800-2023 §8.4");
            }
        }
        return std::make_unique<ReturnStatementNode>(std::move(ret_expr));
    }

    // Break Statement (§12.8)
    if (match(TokenType::TOKEN_BREAK)) {
        std::string f = current.filename;
        size_t l = current.line;
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after break");
        return std::make_unique<BreakStatementNode>(f, l);
    }

    // Continue Statement (§12.8)
    if (match(TokenType::TOKEN_CONTINUE)) {
        std::string f = current.filename;
        size_t l = current.line;
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after continue");
        return std::make_unique<ContinueStatementNode>(f, l);
    }

    // Optional Procedural Lifetime / Variable Qualifiers (§6.8, §8.4)
    bool is_stmt_automatic = false;
    bool is_stmt_static = false;
    bool is_stmt_const = false;
    if (match(TokenType::TOKEN_AUTOMATIC) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "automatic")) {
        is_stmt_automatic = true;
        if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "automatic") advance();
    } else if (match(TokenType::TOKEN_STATIC) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "static")) {
        is_stmt_static = true;
        if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "static") advance();
    }
    if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "const") {
        is_stmt_const = true;
        advance();
    }
    if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") {
        advance();
    }

    // Virtual Interface Variable Declaration (§25.9)
    if (match(TokenType::TOKEN_VIRTUAL)) {
        match(TokenType::TOKEN_INTERFACE);
        std::string iface_name = "";
        std::string modport_name = "";
        if (current.type == TokenType::TOKEN_IDENTIFIER || is_interface_type(current.text)) {
            iface_name = current.text;
            advance();
            if (match(TokenType::TOKEN_HASH)) {
                if (match(TokenType::TOKEN_LPAREN)) {
                    int pdepth = 1;
                    while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                        else if (current.type == TokenType::TOKEN_RPAREN) {
                            pdepth--;
                            if (pdepth == 0) {
                                advance();
                                break;
                            }
                        }
                        advance();
                    }
                }
            }
            if (match(TokenType::TOKEN_DOT)) {
                modport_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected modport name after '.'");
            }
        }
        std::string vname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
        while (match(TokenType::TOKEN_LBRACKET)) {
            while (!match(TokenType::TOKEN_RBRACKET) && current.type != TokenType::TOKEN_EOF) {
                advance();
            }
        }
        std::unique_ptr<ExpressionNode> init_expr = nullptr;
        if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
            init_expr = parse_expression();
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        auto var_stmt = std::make_unique<VarDeclStatementNode>(vname, 64, false, iface_name);
        var_stmt->is_virtual_interface = true;
        var_stmt->interface_name = iface_name;
        var_stmt->modport_name = modport_name;
        var_stmt->init_expr = std::move(init_expr);
        return var_stmt;
    }

    // Covergroup Handle Variable Declaration (§19)
    if (current.type == TokenType::TOKEN_IDENTIFIER && is_covergroup(current.text)) {
        std::string cg_type = current.text;
        advance();
        std::string vname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
        std::unique_ptr<ExpressionNode> init_expr = nullptr;
        if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
            init_expr = parse_expression();
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        auto var_stmt = std::make_unique<VarDeclStatementNode>(vname, 64, false, cg_type);
        var_stmt->is_covergroup_handle = true;
        var_stmt->covergroup_type_name = cg_type;
        var_stmt->init_expr = std::move(init_expr);
        return var_stmt;
    }

    // Subroutine call or assignment via package / class scope (e.g. pkg::task(...) or Cls::s_pub(); or Cls::Inner::task() or Pkg::var = ...)
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
        size_t look = 1;
        while (peek_token_n(look).type == TokenType::TOKEN_COLON_COLON && peek_token_n(look + 1).type == TokenType::TOKEN_IDENTIFIER) {
            look += 2;
        }
        TokenType nxt = peek_token_n(look).type;
        if (nxt == TokenType::TOKEN_LPAREN || nxt == TokenType::TOKEN_SEMICOLON) {
            std::string full_name = current.text;
            advance();
            while (match(TokenType::TOKEN_COLON_COLON)) {
                full_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
            }
            size_t last_col = full_name.rfind("::");
            std::string scope_name = (last_col != std::string::npos) ? full_name.substr(0, last_col) : "";
            std::string task_name = (last_col != std::string::npos) ? full_name.substr(last_col + 2) : full_name;
            std::vector<std::unique_ptr<ExpressionNode>> args;
            std::vector<std::string> arg_names;
            if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                args = std::move(parsed.args);
                arg_names = std::move(parsed.arg_names);
            }
            if (match(TokenType::TOKEN_DOT)) {
                std::string chained = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                while (true) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        auto parsed_sub = parse_call_argument_list();
                    } else if (match(TokenType::TOKEN_LBRACKET)) {
                        parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");
                    }
                    if (match(TokenType::TOKEN_DOT)) {
                        chained += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                        continue;
                    }
                    break;
                }
                if (match(TokenType::TOKEN_EQUAL)) {
                    auto rhs = parse_expression();
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                    return std::make_unique<BlockingAssignNode>(full_name + "." + chained, std::move(rhs));
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after statement");
                return std::make_unique<TaskCallNode>(task_name + "." + chained, std::move(args), scope_name, std::move(arg_names));
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after subroutine call");
            return std::make_unique<TaskCallNode>(task_name, std::move(args), scope_name, std::move(arg_names));
        } else if (nxt == TokenType::TOKEN_EQUAL || nxt == TokenType::TOKEN_ASSIGN) {
            std::string full_name = current.text;
            advance();
            while (match(TokenType::TOKEN_COLON_COLON)) {
                full_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
            }
            advance(); // '='
            auto rhs = parse_expression();
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
            return std::make_unique<BlockingAssignNode>(full_name, std::move(rhs));
        } else if (nxt == TokenType::TOKEN_LE) {
            std::string full_name = current.text;
            advance();
            while (match(TokenType::TOKEN_COLON_COLON)) {
                full_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
            }
            advance(); // '<='
            auto rhs = parse_expression();
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after non-blocking assignment");
            return std::make_unique<NonBlockingAssignNode>(full_name, std::move(rhs));
        } else if (nxt == TokenType::TOKEN_DOT) {
            std::string full_name = current.text;
            advance();
            while (match(TokenType::TOKEN_COLON_COLON)) {
                full_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
            }
            while (match(TokenType::TOKEN_DOT)) {
                full_name += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
            }
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                return std::make_unique<BlockingAssignNode>(full_name, std::move(rhs));
            } else if (match(TokenType::TOKEN_LE)) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                return std::make_unique<NonBlockingAssignNode>(full_name, std::move(rhs));
            }
        }
    }

    // Class Handle Variable Declaration (§8.4) or Static Scope Resolution (§8.25)
    // Or lookahead for user-defined types (e.g. unknown class / interface type declared in another file)
    std::string maybe_cls_ident = current.text;
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
        maybe_cls_ident += "::" + peek_token_n(2).text;
    }
    bool is_type_param = false;
    if (current_parsing_class && current.type == TokenType::TOKEN_IDENTIFIER) {
        for (const auto& p : current_parsing_class->parameters) {
            if (p.name == current.text) {
                is_type_param = true;
                break;
            }
        }
    }
    if (current.type == TokenType::TOKEN_IDENTIFIER && is_module_type_parameter(current.text)) {
        is_type_param = true;
    }
    bool is_class_type = (current.type == TokenType::TOKEN_IDENTIFIER && (is_class(current.text) || is_known_class(current.text) || is_class(maybe_cls_ident) || is_known_class(maybe_cls_ident) || is_type_param));
    bool is_udt_decl = false;
    if (current.type == TokenType::TOKEN_IDENTIFIER && current.text != "var" && !is_type_identifier(current.text) &&
        !is_covergroup(current.text) && !is_interface_type(current.text)) {
        TokenType next_tok = peek_token().type;
        if (next_tok == TokenType::TOKEN_IDENTIFIER || next_tok == TokenType::TOKEN_HASH) {
            is_udt_decl = true;
        } else if (next_tok == TokenType::TOKEN_COLON_COLON && (peek_token_n(3).type == TokenType::TOKEN_IDENTIFIER || peek_token_n(3).type == TokenType::TOKEN_HASH)) {
            is_udt_decl = true;
        }
    }

    if (is_class_type || is_udt_decl) {
        std::string class_type = parse_class_type_and_specialize();
        if (class_type.find("::") != std::string::npos && match(TokenType::TOKEN_LPAREN)) {
            size_t cpos = class_type.rfind("::");
            std::string s_scope = class_type.substr(0, cpos);
            std::string s_method = class_type.substr(cpos + 2);
            auto parsed = parse_call_argument_list();
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after static method call");
            return std::make_unique<TaskCallNode>(s_method, std::move(parsed.args), s_scope, std::move(parsed.arg_names));
        }
        if (class_type.find("::") != std::string::npos && match(TokenType::TOKEN_SEMICOLON)) {
            size_t cpos = class_type.rfind("::");
            std::string s_scope = class_type.substr(0, cpos);
            std::string s_method = class_type.substr(cpos + 2);
            return std::make_unique<TaskCallNode>(s_method, std::vector<std::unique_ptr<ExpressionNode>>(), s_scope);
        }
        if (match(TokenType::TOKEN_COLON_COLON)) {
            std::string member = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected member name after '::'");
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                class_type = class_type + "::" + member;
            } else if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                return std::make_unique<BlockingAssignNode>(class_type + "::" + member, std::move(rhs));
            } else if (match(TokenType::TOKEN_LPAREN)) {
                auto parsed = parse_call_argument_list();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after static method call");
                return std::make_unique<TaskCallNode>(member, std::move(parsed.args), class_type, std::move(parsed.arg_names));
            } else {
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after static member statement");
                return std::make_unique<TaskCallNode>(member, std::vector<std::unique_ptr<ExpressionNode>>(), class_type);
            }
        }
        std::vector<std::unique_ptr<StatementNode>> vstmts;
        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
            uint32_t arr_size = 0;
            if (match(TokenType::TOKEN_LBRACKET)) {
                if (current.type == TokenType::TOKEN_NUMBER) {
                    arr_size = (uint32_t)current.num_val;
                    advance();
                }
                while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                match(TokenType::TOKEN_RBRACKET);
            }
            std::unique_ptr<ExpressionNode> init_expr = nullptr;
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                init_expr = parse_expression();
            }
            bool is_actual_class = is_class(class_type) || is_known_class(class_type) || (current_parsing_class && is_type_param);
            if (!is_actual_class && class_type.find("::") != std::string::npos) {
                size_t p = class_type.rfind("::");
                std::string base_cls = class_type.substr(p + 2);
                if (is_class(base_cls) || is_known_class(base_cls)) is_actual_class = true;
            }
            uint32_t var_w = is_actual_class ? 64 : 0;
            if (!is_actual_class) {
                std::string res_t = resolve_imported_type_name(class_type);
                auto st = get_struct_typedef(res_t.empty() ? class_type : res_t);
                if (st) var_w = st->total_width;
                else {
                    SimpleTypedef st_info;
                    if (get_simple_typedef(res_t.empty() ? class_type : res_t, st_info)) {
                        var_w = st_info.width;
                    }
                }
                current_scope_var_types[vname] = class_type;
            }
            if (arr_size > 0) {
                for (uint32_t i = 0; i < arr_size; ++i) {
                    auto elem_stmt = std::make_unique<VarDeclStatementNode>(vname + "[" + std::to_string(i) + "]", var_w, false, class_type);
                    if (is_actual_class) {
                        elem_stmt->is_class_handle = true;
                        elem_stmt->class_type_name = class_type;
                    }
                    vstmts.push_back(std::move(elem_stmt));
                }
            }
            auto var_stmt = std::make_unique<VarDeclStatementNode>(vname, var_w, false, class_type);
            if (is_actual_class) {
                var_stmt->is_class_handle = true;
                var_stmt->class_type_name = class_type;
            }
            var_stmt->init_expr = std::move(init_expr);
            vstmts.push_back(std::move(var_stmt));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
        auto struct_node = parse_struct_or_union_body();
        std::string anon_type = "__anon_struct_or_union_" + std::to_string(anon_struct_counter++);
        struct_typedef_map[anon_type] = struct_node;
        if (current_parsing_module) {
            current_parsing_module->struct_typedefs[anon_type] = struct_node;
            current_parsing_module->typedefs.push_back(std::make_unique<TypedefNode>(anon_type, struct_node));
            current_parsing_module->type_dimensions[anon_type] = VariableDimMetadata{anon_type, {ArrayDimInfo{(int64_t)struct_node->total_width - 1, 0, false}}, 0, true};
        }
        if (struct_node->is_packed && struct_node->total_width > 0) {
            VariableDimMetadata svdm;
            svdm.name = anon_type;
            svdm.dimensions.push_back(ArrayDimInfo{(int64_t)struct_node->total_width - 1, 0, false});
            svdm.unpacked_dims = 0;
            svdm.is_vector_or_array = true;
            global_type_dimensions[anon_type] = svdm;
        }

        std::vector<AstDimension> packed_dims;
        while (match(TokenType::TOKEN_LBRACKET)) {
            auto l = parse_expression();
            std::unique_ptr<ExpressionNode> r = nullptr;
            if (match(TokenType::TOKEN_COLON)) {
                r = parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in packed range");
            AstDimension ad;
            ad.left_expr = l->clone();
            ad.right_expr = r ? r->clone() : nullptr;
            ad.is_single = (r == nullptr);
            packed_dims.push_back(std::move(ad));
        }

        std::vector<std::unique_ptr<StatementNode>> vstmts;
        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
            auto var_stmt = std::make_unique<VarDeclStatementNode>(vname, struct_node->total_width, struct_node->is_signed, anon_type);
            var_stmt->packed_dimensions = packed_dims;
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_DOLLAR)) {
                    var_stmt->is_queue = true;
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    var_stmt->is_dynamic_array = true;
                } else {
                    var_stmt->is_unpacked_array = true;
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    var_stmt->unpacked_dimensions.push_back(std::move(ad));
                }
            }
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                var_stmt->init_expr = parse_expression();
            }
            vstmts.push_back(std::move(var_stmt));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    // 1. Variable Declarations in Procedural Scopes (integer i; logic [7:0] temp; state_t s;)
    bool is_procedural_param = false;
    if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
        is_procedural_param = true;
        advance();
        if (current.type == TokenType::TOKEN_TYPE || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "type")) {
            advance();
            while (true) {
                std::string pname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                if (match(TokenType::TOKEN_EQUAL)) {
                    std::string def_type = current.text;
                    advance();
                    while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_COLON_COLON || current.type == TokenType::TOKEN_HASH || current.type == TokenType::TOKEN_LBRACKET) {
                        if (match(TokenType::TOKEN_LBRACKET)) {
                            def_type += "[";
                            while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) {
                                def_type += current.text;
                                advance();
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in type parameter default");
                            def_type += "]";
                        } else {
                            def_type += current.text;
                            advance();
                        }
                    }
                    simple_typedef_map[pname] = SimpleTypedef(pname, def_type, 32, false);
                    global_simple_typedefs[pname] = 32;
                    if (current_parsing_module) {
                        current_parsing_module->simple_typedefs[pname] = SimpleTypedef(pname, def_type, 32, false);
                    }
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
            return std::make_unique<BlockStatementNode>(std::vector<std::unique_ptr<StatementNode>>());
        }
    }

    bool is_procedural_static = is_stmt_static;
    bool is_procedural_automatic = is_stmt_automatic;
    if (match(TokenType::TOKEN_STATIC) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "static")) {
        is_procedural_static = true;
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
    } else if (match(TokenType::TOKEN_AUTOMATIC) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "automatic")) {
        is_procedural_automatic = true;
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
    }

    std::string proc_type_name = "";
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
        std::string p_name = current.text;
        advance(); // consume package identifier
        advance(); // consume '::'
        std::string t_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected type identifier after '::'");
        proc_type_name = p_name + "::" + t_name;
    } else if (current.type == TokenType::TOKEN_IDENTIFIER && (is_typedef(current.text) || is_simple_typedef(current.text) || is_unpacked_array_typedef(current.text) || find_type_dim_metadata(current.text) != nullptr || is_module_type_parameter(current.text))) {
        proc_type_name = current.text;
        advance();
    }

    if (!proc_type_name.empty()) {
        std::string type_name = resolve_imported_type_name(proc_type_name);
        auto enum_info = get_enum_typedef(type_name);
        auto struct_info = get_struct_typedef(type_name);
        SimpleTypedef simple_info;
        bool has_simple = get_simple_typedef(type_name, simple_info);
        const UnpackedArrayTypedef* uarr_info = get_unpacked_array_typedef(type_name);
        const VariableDimMetadata* dim_meta = find_type_dim_metadata(type_name);
        uint32_t width = uarr_info ? uarr_info->total_bit_width() : (struct_info ? struct_info->total_width : (enum_info ? enum_info->base_width : (has_simple ? simple_info.width : 32)));
        if (dim_meta) {
            uint32_t pw = 1;
            for (const auto& d : dim_meta->dimensions) {
                if (!d.is_unpacked) pw *= (uint32_t)d.size();
            }
            if (pw > 1) width = pw;
        }
        bool is_signed_var = uarr_info ? uarr_info->elem_signed : (struct_info ? struct_info->is_signed : (enum_info ? enum_info->is_signed : (has_simple ? simple_info.is_signed : false)));

        std::vector<AstDimension> packed_dims;
        while (match(TokenType::TOKEN_LBRACKET)) {
            auto msb = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in packed range");
            auto lsb = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in packed range");
            AstDimension ad;
            ad.left_expr = msb->clone();
            ad.right_expr = lsb->clone();
            ad.is_single = false;
            packed_dims.push_back(std::move(ad));
            if (auto nm = dynamic_cast<NumberNode*>(msb.get())) {
                if (auto nl = dynamic_cast<NumberNode*>(lsb.get())) {
                    uint32_t dim_w = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                    width *= dim_w;
                }
            }
        }

        std::vector<std::unique_ptr<StatementNode>> vstmts;
        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
            bool is_q = false;
            bool is_dyn = (uarr_info && uarr_info->is_dynamic_array);
            bool is_assoc = false;
            std::string assoc_key_type = "";
            uint32_t assoc_key_width = 32;
            std::vector<AstDimension> unpacked_dims;
            while (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_REP_CONSEC) {
                if (match(TokenType::TOKEN_REP_CONSEC)) {
                    is_assoc = true;
                    assoc_key_type = "*";
                    assoc_key_width = 64;
                    match(TokenType::TOKEN_RBRACKET);
                    continue;
                }
                advance(); // consume '['
                if (match(TokenType::TOKEN_DOLLAR)) {
                    is_q = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    is_dyn = true;
                } else if (is_assoc_key_token(current)) {
                    is_assoc = true;
                    parse_assoc_key_type(assoc_key_type, assoc_key_width);
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                } else {
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    unpacked_dims.push_back(std::move(ad));
                }
            }
            std::unique_ptr<ExpressionNode> init_expr = nullptr;
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                init_expr = parse_expression();
            }
            uint32_t var_decl_w = is_dyn ? (uarr_info ? uarr_info->elem_width : width) : width;
            current_scope_var_types[vname] = type_name;
            auto vstmt = std::make_unique<VarDeclStatementNode>(vname, var_decl_w, is_signed_var, type_name, is_q, is_dyn, is_assoc, assoc_key_type, assoc_key_width);
            vstmt->is_static = is_procedural_static;
            vstmt->packed_dimensions = packed_dims;
            vstmt->unpacked_dimensions = std::move(unpacked_dims);
            if (uarr_info && !uarr_info->is_dynamic_array) {
                vstmt->is_unpacked_array = true;
                vstmt->elem_width = uarr_info->elem_width;
                vstmt->array_size = uarr_info->array_size;
                vstmt->arr_start_idx = uarr_info->start_idx;
                vstmt->arr_end_idx = uarr_info->end_idx;
            }
            vstmt->init_expr = std::move(init_expr);
            register_local_decl_var(vname, width, is_signed_var, type_name);
            vstmts.push_back(std::move(vstmt));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    if (current.type == TokenType::TOKEN_TYPE) {
        TypeInferenceResult inf = parse_type_spec_from_type_op();
        std::vector<std::unique_ptr<StatementNode>> vstmts;
        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
            bool is_q = false;
            bool is_dyn = false;
            bool is_assoc = false;
            std::string assoc_key_type = "";
            uint32_t assoc_key_width = 32;
            std::vector<AstDimension> unpacked_dims;
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_DOLLAR)) {
                    is_q = true;
                    if (match(TokenType::TOKEN_COLON)) parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    continue;
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    is_dyn = true;
                    continue;
                } else if (is_assoc_key_token(current)) {
                    is_assoc = true;
                    parse_assoc_key_type(assoc_key_type, assoc_key_width);
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                    continue;
                } else {
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    unpacked_dims.push_back(std::move(ad));
                }
            }
            std::unique_ptr<ExpressionNode> init_expr = nullptr;
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                init_expr = parse_expression();
            }
            auto vnode = std::make_unique<VarDeclStatementNode>(vname, inf.width, inf.is_signed, inf.type_name, is_q, is_dyn, is_assoc, assoc_key_type, assoc_key_width);
            vnode->is_static = is_procedural_static;
            vnode->is_class_handle = inf.is_class_handle;
            vnode->class_type_name = inf.class_type_name;
            if (vnode->is_class_handle) vnode->width = 64;
            vnode->is_covergroup_handle = inf.is_covergroup_handle;
            vnode->covergroup_type_name = inf.covergroup_type_name;
            vnode->is_virtual_interface = inf.is_virtual_interface;
            vnode->interface_name = inf.interface_name;
            vnode->modport_name = inf.modport_name;
            if (inf.msb && inf.lsb) {
                AstDimension ad;
                ad.left_expr = inf.msb->clone();
                ad.right_expr = inf.lsb->clone();
                ad.is_single = false;
                vnode->packed_dimensions.push_back(std::move(ad));
            }
            vnode->unpacked_dimensions = std::move(unpacked_dims);
            vnode->init_expr = std::move(init_expr);

            register_local_decl_var(vname, inf.width, inf.is_signed, inf.type_name, inf.msb ? inf.msb->clone() : nullptr, inf.lsb ? inf.lsb->clone() : nullptr);

            vstmts.push_back(std::move(vnode));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    bool has_var_kw = false;
    if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") {
        has_var_kw = true;
        advance();
    }

    bool is_shortreal_var = (current.type == TokenType::TOKEN_SHORTREAL ||
                            (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortreal"));
    bool is_real_var = (current.type == TokenType::TOKEN_REAL || is_shortreal_var ||
                        (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "real" || current.text == "realtime")));
    bool is_ident_int_type = (current.type == TokenType::TOKEN_IDENTIFIER &&
                              (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "time"));
    bool is_ident_string_type = (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "string");
    bool is_ident_unsigned_type = (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned"));
    bool is_chandle_stmt = (current.type == TokenType::TOKEN_CHANDLE ||
                            (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "chandle"));
    bool is_semaphore_stmt = (current.type == TokenType::TOKEN_SEMAPHORE ||
                             (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "semaphore"));
    bool is_mailbox_stmt = (current.type == TokenType::TOKEN_MAILBOX ||
                           (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "mailbox"));

    if (current.type == TokenType::TOKEN_EVENT || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "event")) {
        advance();
        std::vector<std::unique_ptr<StatementNode>> vstmts;
        while (true) {
            std::string ev_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected event identifier");
            while (match(TokenType::TOKEN_LBRACKET)) {
                while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
            }
            current_scope_var_types[ev_name] = "event";
            if (current_parsing_module) {
                current_parsing_module->events.push_back(ev_name);
                PortNode pnode(ev_name, "internal", nullptr, nullptr, false, NetKind::VAR);
                pnode.type_name = "event";
                current_parsing_module->signals.push_back(std::move(pnode));
            }
            vstmts.push_back(std::make_unique<VarDeclStatementNode>(ev_name, 0, false, "event"));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after event declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    if (has_var_kw || is_procedural_param || is_procedural_static || is_procedural_automatic ||
        current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
        current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
        current.type == TokenType::TOKEN_BIT || is_real_var ||
        current.type == TokenType::TOKEN_UNSIGNED ||
        is_ident_int_type || is_ident_string_type || is_ident_unsigned_type || is_chandle_stmt || is_semaphore_stmt || is_mailbox_stmt) {

        bool explicit_signed = false;
        bool explicit_unsigned = false;
        if (current.type == TokenType::TOKEN_SIGNED) {
            explicit_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
            explicit_unsigned = true;
            advance();
        }

        bool has_type_kw = (current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
                            current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
                            current.type == TokenType::TOKEN_BIT || is_real_var ||
                            is_ident_int_type || is_ident_string_type || is_chandle_stmt || is_semaphore_stmt || is_mailbox_stmt);
        bool is_int = (current.type == TokenType::TOKEN_INTEGER);
        std::string int_type_name = "";
        if (current.type == TokenType::TOKEN_IDENTIFIER &&
            (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "time")) {
            int_type_name = current.text;
            is_int = true;
        }
        if (has_type_kw) {
            advance();
        }
        if (is_mailbox_stmt && match(TokenType::TOKEN_HASH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in mailbox parameter");
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing mailbox parameter");
        }
        if (current.type == TokenType::TOKEN_SIGNED) {
            explicit_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
            explicit_unsigned = true;
            advance();
        }

        bool is_signed_var = false;
        if (explicit_signed) is_signed_var = true;
        else if (explicit_unsigned) is_signed_var = false;
        else if (is_int) is_signed_var = (int_type_name != "time");

        uint32_t width = (is_chandle_stmt || is_semaphore_stmt || is_mailbox_stmt) ? 64 :
                         (is_ident_string_type ? 64 :
                         (is_int ? 32 :
                         (is_shortreal_var ? 32 :
                         (is_real_var ? 64 :
                         (is_procedural_param ? 32 : 1)))));
        if (int_type_name == "byte") width = 8;
        else if (int_type_name == "shortint") width = 16;
        else if (int_type_name == "longint" || int_type_name == "time") width = 64;

        std::vector<AstDimension> packed_dims;
        while (match(TokenType::TOKEN_LBRACKET)) {
            auto msb_e = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in range");
            auto lsb_e = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
            if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                    width = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                }
            }
            AstDimension ad;
            ad.left_expr = msb_e->clone();
            ad.right_expr = lsb_e->clone();
            ad.is_single = false;
            packed_dims.push_back(std::move(ad));
        }

        std::vector<std::unique_ptr<StatementNode>> vstmts;
        std::string tname = is_chandle_stmt ? "chandle" : (is_semaphore_stmt ? "semaphore" : (is_mailbox_stmt ? "mailbox" : (is_shortreal_var ? "shortreal" : (is_real_var ? "real" : (is_ident_string_type ? "string" : (!int_type_name.empty() ? int_type_name : ""))))));
        while (true) {
            std::string vname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected variable identifier");
            bool is_q = false;
            bool is_dyn = false;
            bool is_assoc = false;
            std::string assoc_key_type = "";
            uint32_t assoc_key_width = 32;
            std::vector<AstDimension> unpacked_dims;
            while (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_REP_CONSEC) {
                if (match(TokenType::TOKEN_REP_CONSEC)) {
                    is_assoc = true;
                    assoc_key_type = "*";
                    assoc_key_width = 64;
                    match(TokenType::TOKEN_RBRACKET);
                    continue;
                }
                advance(); // consume '['
                if (match(TokenType::TOKEN_DOLLAR)) {
                    is_q = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    continue;
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    is_dyn = true;
                    continue;
                } else if (is_assoc_key_token(current)) {
                    is_assoc = true;
                    parse_assoc_key_type(assoc_key_type, assoc_key_width);
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                    continue;
                } else {
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    unpacked_dims.push_back(std::move(ad));
                }
            }
            std::unique_ptr<ExpressionNode> init_expr = nullptr;
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                init_expr = parse_expression();
            }
            current_scope_var_types[vname] = tname;
            auto vnode = std::make_unique<VarDeclStatementNode>(vname, width, is_signed_var, tname, is_q, is_dyn, is_assoc, assoc_key_type, assoc_key_width);
            vnode->is_static = is_procedural_static;
            std::vector<AstDimension> cloned_packed;
            for (const auto& pd : packed_dims) {
                AstDimension cad;
                cad.left_expr = pd.left_expr ? pd.left_expr->clone() : nullptr;
                cad.right_expr = pd.right_expr ? pd.right_expr->clone() : nullptr;
                cad.is_single = pd.is_single;
                cloned_packed.push_back(std::move(cad));
            }
            vnode->packed_dimensions = std::move(cloned_packed);
            if (!unpacked_dims.empty() && !is_dyn && !is_q && !is_assoc) {
                vnode->is_unpacked_array = true;
                vnode->elem_width = width;
                uint32_t tot_sz = 1;
                for (const auto& ud : unpacked_dims) {
                    if (auto nm = dynamic_cast<NumberNode*>(ud.left_expr.get())) {
                        if (ud.is_single) {
                            tot_sz *= (nm->aval > 0 ? (uint32_t)nm->aval : 1);
                        } else if (ud.right_expr) {
                            if (auto nr = dynamic_cast<NumberNode*>(ud.right_expr.get())) {
                                uint32_t dsz = (nm->aval >= nr->aval) ? (uint32_t)(nm->aval - nr->aval + 1) : (uint32_t)(nr->aval - nm->aval + 1);
                                tot_sz *= dsz;
                            }
                        }
                    }
                }
                vnode->array_size = tot_sz;
            }
            vnode->unpacked_dimensions = std::move(unpacked_dims);
            vnode->is_chandle = is_chandle_stmt;
            vnode->is_semaphore = is_semaphore_stmt;
            vnode->is_mailbox = is_mailbox_stmt;
            vnode->init_expr = std::move(init_expr);
            std::unique_ptr<ExpressionNode> d_msb = packed_dims.empty() ? nullptr : packed_dims[0].left_expr->clone();
            std::unique_ptr<ExpressionNode> d_lsb = packed_dims.empty() ? nullptr : packed_dims[0].right_expr->clone();
            register_local_decl_var(vname, width, is_signed_var, tname, std::move(d_msb), std::move(d_lsb));
            vstmts.push_back(std::move(vnode));
            if (match(TokenType::TOKEN_COMMA)) {
                if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") {
                    advance();
                }
                if (current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_LOGIC ||
                    current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_REG ||
                    (current.type == TokenType::TOKEN_IDENTIFIER &&
                     (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint"))) {
                    tname = current.text;
                    if (current.type == TokenType::TOKEN_BIT) { width = 1; is_signed_var = false; }
                    else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG) { width = 1; is_signed_var = false; }
                    else if (current.type == TokenType::TOKEN_INTEGER || current.text == "int") { width = 32; is_signed_var = true; }
                    else if (current.text == "byte") { width = 8; is_signed_var = true; }
                    else if (current.text == "shortint") { width = 16; is_signed_var = true; }
                    else if (current.text == "longint") { width = 64; is_signed_var = true; }
                    advance();
                    packed_dims.clear();
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        auto msb = parse_expression();
                        expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                        auto lsb = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                        AstDimension dim;
                        dim.left_expr = std::move(msb);
                        dim.right_expr = std::move(lsb);
                        dim.is_single = false;
                        packed_dims.push_back(std::move(dim));
                    }
                }
                continue;
            }
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after variable declaration");
        if (vstmts.size() == 1) return std::move(vstmts[0]);
        return std::make_unique<BlockStatementNode>(std::move(vstmts));
    }

    // Cycle Delay Statement (##N; or ##(expr);)
    {
        bool handled = false;
        auto ctrl_s = parse_control_or_system_stmt(stmt_label, handled);
        if (handled) return ctrl_s;
    }
    if (match(TokenType::TOKEN_PLUS_PLUS)) {
        std::string target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '++'");
        if (match(TokenType::TOKEN_LBRACKET)) {
            auto idx_expr = parse_expression();
            std::unique_ptr<ExpressionNode> lsb_expr = nullptr;
            bool is_plus_c = false, is_minus_c = false;
            if (match(TokenType::TOKEN_COLON)) {
                lsb_expr = parse_expression();
            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                is_plus_c = true;
                lsb_expr = parse_expression();
            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                is_minus_c = true;
                lsb_expr = parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in bit select");
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '++<ident>[...]'");
            auto lhs_idx = std::make_unique<IndexSelectNode>(target, idx_expr->clone());
            if (lsb_expr) {
                lhs_idx->lsb_expr = lsb_expr->clone();
                lhs_idx->is_part_select = true;
                lhs_idx->is_plus_colon = is_plus_c;
                lhs_idx->is_minus_colon = is_minus_c;
            }
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto add = std::make_unique<BinaryOpNode>("+", std::move(lhs_idx), std::move(one));
            auto node = std::make_unique<BlockingAssignNode>(target, std::move(add), std::move(idx_expr));
            node->bit_lsb = std::move(lsb_expr);
            node->is_plus_colon = is_plus_c;
            node->is_minus_colon = is_minus_c;
            return node;
        } else {
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '++<ident>'");
            auto lhs_id = std::make_unique<IdentifierNode>(target);
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto add = std::make_unique<BinaryOpNode>("+", std::move(lhs_id), std::move(one));
            return std::make_unique<BlockingAssignNode>(target, std::move(add));
        }
    }

    if (match(TokenType::TOKEN_MINUS_MINUS)) {
        std::string target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '--'");
        if (match(TokenType::TOKEN_LBRACKET)) {
            auto idx_expr = parse_expression();
            std::unique_ptr<ExpressionNode> lsb_expr = nullptr;
            bool is_plus_c = false, is_minus_c = false;
            if (match(TokenType::TOKEN_COLON)) {
                lsb_expr = parse_expression();
            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                is_plus_c = true;
                lsb_expr = parse_expression();
            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                is_minus_c = true;
                lsb_expr = parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in bit select");
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '--<ident>[...]'");
            auto lhs_idx = std::make_unique<IndexSelectNode>(target, idx_expr->clone());
            if (lsb_expr) {
                lhs_idx->lsb_expr = lsb_expr->clone();
                lhs_idx->is_part_select = true;
                lhs_idx->is_plus_colon = is_plus_c;
                lhs_idx->is_minus_colon = is_minus_c;
            }
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto sub = std::make_unique<BinaryOpNode>("-", std::move(lhs_idx), std::move(one));
            auto node = std::make_unique<BlockingAssignNode>(target, std::move(sub), std::move(idx_expr));
            node->bit_lsb = std::move(lsb_expr);
            node->is_plus_colon = is_plus_c;
            node->is_minus_colon = is_minus_c;
            return node;
        } else {
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '--<ident>'");
            auto lhs_id = std::make_unique<IdentifierNode>(target);
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto sub = std::make_unique<BinaryOpNode>("-", std::move(lhs_id), std::move(one));
            return std::make_unique<BlockingAssignNode>(target, std::move(sub));
        }
    }

    // 15. Identifiers (Assignments, Bit-Selects, Memory Writes, Task Calls)
    if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_THIS || current.type == TokenType::TOKEN_SUPER) {
        std::string ident = current.text;
        advance();
        while (match(TokenType::TOKEN_DOT)) {
            if (current.type == TokenType::TOKEN_NEW) {
                ident += ".new";
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER ||
                       current.type == TokenType::TOKEN_GATE_AND ||
                       current.type == TokenType::TOKEN_GATE_OR ||
                       current.type == TokenType::TOKEN_GATE_XOR ||
                       current.type == TokenType::TOKEN_OR ||
                       current.type == TokenType::TOKEN_UNIQUE) {
                ident += "." + current.text;
                advance();
            } else {
                ident += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
            }
        }

        if (current_parsing_module && current_parsing_module->genvars.count(ident)) {
            bool is_declared_var = false;
            for (const auto& s : current_parsing_module->signals) {
                if (s.name == ident) { is_declared_var = true; break; }
            }
            if (!is_declared_var) {
                for (const auto& p : current_parsing_module->ports) {
                    if (p.name == ident) { is_declared_var = true; break; }
                }
            }
            if (!is_declared_var && lookup_local_decl_var(ident) != nullptr) {
                is_declared_var = true;
            }
            if (!is_declared_var) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: genvar '" + ident + "' modified in procedural context per IEEE 1800-2023 section 27.4");
            }
        }

        if (match(TokenType::TOKEN_LBRACKET)) {
            auto idx_expr = parse_expression();
            std::unique_ptr<ExpressionNode> lsb_expr = nullptr;
            bool is_plus_c = false;
            bool is_minus_c = false;
            if (match(TokenType::TOKEN_COLON)) {
                lsb_expr = parse_expression();
            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                lsb_expr = parse_expression();
                is_plus_c = true;
            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                lsb_expr = parse_expression();
                is_minus_c = true;
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");

            std::unique_ptr<ExpressionNode> idx_expr2 = nullptr;
            std::unique_ptr<ExpressionNode> lsb_expr2 = nullptr;
            bool is_plus_c2 = false;
            bool is_minus_c2 = false;
            bool has_dim2 = false;
            if (match(TokenType::TOKEN_LBRACKET)) {
                has_dim2 = true;
                idx_expr2 = parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    lsb_expr2 = parse_expression();
                } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                    lsb_expr2 = parse_expression();
                    is_plus_c2 = true;
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    lsb_expr2 = parse_expression();
                    is_minus_c2 = true;
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");
            }

            std::vector<std::unique_ptr<ExpressionNode>> extra_indices;
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto extra_idx = parse_expression();
                if (match(TokenType::TOKEN_COLON) || match(TokenType::TOKEN_PLUS_COLON) || match(TokenType::TOKEN_MINUS_COLON)) {
                    parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");
                extra_indices.push_back(std::move(extra_idx));
            }

            std::string post_member_name = "";
            while (match(TokenType::TOKEN_DOT)) {
                std::string m = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                if (!post_member_name.empty()) post_member_name += ".";
                post_member_name += m;
                while (current.type == TokenType::TOKEN_LBRACKET) {
                    int depth = 1;
                    size_t k = 1;
                    bool is_slice = false;
                    while (depth > 0) {
                        Token t = peek_token_n(k++);
                        if (t.type == TokenType::TOKEN_EOF) break;
                        if (t.type == TokenType::TOKEN_LBRACKET) depth++;
                        else if (t.type == TokenType::TOKEN_RBRACKET) depth--;
                        else if (depth == 1 && (t.type == TokenType::TOKEN_COLON || t.type == TokenType::TOKEN_PLUS_COLON || t.type == TokenType::TOKEN_MINUS_COLON)) is_slice = true;
                    }
                    Token after = (depth == 0) ? peek_token_n(k) : Token();
                    if (is_slice || after.type == TokenType::TOKEN_EQUAL || after.type == TokenType::TOKEN_LE || (after.type != TokenType::TOKEN_DOT && after.type != TokenType::TOKEN_LBRACKET)) {
                        break;
                    }
                    advance();
                    post_member_name += "[";
                    auto sub_e = parse_expression();
                    if (auto num = dynamic_cast<NumberNode*>(sub_e.get())) {
                        post_member_name += std::to_string(num->aval);
                    } else if (auto id = dynamic_cast<IdentifierNode*>(sub_e.get())) {
                        post_member_name += id->name;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index in member select");
                    post_member_name += "]";
                }
            }
            if (!post_member_name.empty()) {
                std::unique_ptr<ExpressionNode> mem_msb = nullptr;
                std::unique_ptr<ExpressionNode> mem_lsb = nullptr;
                bool has_mem_sel = false;
                bool is_part_sel = false;
                bool is_indexed_part_sel = false;
                bool is_plus_c = true;
                if (match(TokenType::TOKEN_LBRACKET)) {
                    has_mem_sel = true;
                    mem_msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        is_part_sel = true;
                        mem_lsb = parse_expression();
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        is_part_sel = true;
                        is_indexed_part_sel = true;
                        is_plus_c = true;
                        mem_lsb = parse_expression();
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        is_part_sel = true;
                        is_indexed_part_sel = true;
                        is_plus_c = false;
                        mem_lsb = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index in member select");
                }
                if (match(TokenType::TOKEN_EQUAL)) {
                    uint64_t intra_delay = 0;
                    bool has_intra_ev = false;
                    EdgeType intra_edge = EdgeType::LEVEL;
                    std::string intra_sig = "";
                    parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

                    auto rhs = parse_expression();
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                    auto node = std::make_unique<MemAssignNode>(ident, std::move(idx_expr), std::move(rhs), false, intra_delay);
                    node->member_name = post_member_name;
                    node->has_member_select = has_mem_sel;
                    node->is_part_select = is_part_sel;
                    node->is_indexed_part_select = is_indexed_part_sel;
                    node->is_plus_colon = is_plus_c;
                    node->member_msb_expr = std::move(mem_msb);
                    node->member_lsb_expr = std::move(mem_lsb);
                    if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                    return node;
                }
                if (match(TokenType::TOKEN_LE)) {
                    if (in_final_procedure) {
                        throw std::runtime_error("Nonblocking assignment '<=' is illegal in a final procedure per IEEE 1800-2023 section 9.2.3");
                    }
                    uint64_t intra_delay = 0;
                    bool has_intra_ev = false;
                    EdgeType intra_edge = EdgeType::LEVEL;
                    std::string intra_sig = "";
                    parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

                    auto rhs = parse_expression();
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after non-blocking assignment");
                    auto node = std::make_unique<MemAssignNode>(ident, std::move(idx_expr), std::move(rhs), true, intra_delay);
                    node->member_name = post_member_name;
                    node->has_member_select = has_mem_sel;
                    node->is_part_select = is_part_sel;
                    node->is_indexed_part_select = is_indexed_part_sel;
                    node->is_plus_colon = is_plus_c;
                    node->member_msb_expr = std::move(mem_msb);
                    node->member_lsb_expr = std::move(mem_lsb);
                    if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                    return node;
                }
                std::string idx_str = "0";
                if (auto num = dynamic_cast<NumberNode*>(idx_expr.get())) idx_str = std::to_string(num->aval);
                ident += "[" + idx_str + "]." + post_member_name;
                idx_expr = nullptr;
            } else if (match(TokenType::TOKEN_EQUAL)) {
                uint64_t intra_delay = 0;
                bool has_intra_ev = false;
                EdgeType intra_edge = EdgeType::LEVEL;
                std::string intra_sig = "";
                parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                auto node = std::make_unique<BlockingAssignNode>(ident, std::move(rhs), std::move(idx_expr), intra_delay);
                node->bit_lsb = std::move(lsb_expr);
                node->is_plus_colon = is_plus_c;
                node->is_minus_colon = is_minus_c;
                node->bit_idx2 = std::move(idx_expr2);
                node->bit_lsb2 = std::move(lsb_expr2);
                node->is_plus_colon2 = is_plus_c2;
                node->is_minus_colon2 = is_minus_c2;
                node->extra_indices = std::move(extra_indices);
                if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                return node;
            }
            if (match(TokenType::TOKEN_PLUS_PLUS)) {
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '++'");
                auto lhs_idx = std::make_unique<IndexSelectNode>(ident, idx_expr ? idx_expr->clone() : nullptr);
                if (lsb_expr) {
                    lhs_idx->lsb_expr = lsb_expr->clone();
                    lhs_idx->is_part_select = true;
                    lhs_idx->is_plus_colon = is_plus_c;
                    lhs_idx->is_minus_colon = is_minus_c;
                }
                auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
                auto add = std::make_unique<BinaryOpNode>("+", std::move(lhs_idx), std::move(one));
                auto node = std::make_unique<BlockingAssignNode>(ident, std::move(add), std::move(idx_expr));
                node->bit_lsb = std::move(lsb_expr);
                node->is_plus_colon = is_plus_c;
                node->is_minus_colon = is_minus_c;
                return node;
            }
            if (match(TokenType::TOKEN_MINUS_MINUS)) {
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '--'");
                auto lhs_idx = std::make_unique<IndexSelectNode>(ident, idx_expr ? idx_expr->clone() : nullptr);
                if (lsb_expr) {
                    lhs_idx->lsb_expr = lsb_expr->clone();
                    lhs_idx->is_part_select = true;
                    lhs_idx->is_plus_colon = is_plus_c;
                    lhs_idx->is_minus_colon = is_minus_c;
                }
                auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
                auto sub = std::make_unique<BinaryOpNode>("-", std::move(lhs_idx), std::move(one));
                auto node = std::make_unique<BlockingAssignNode>(ident, std::move(sub), std::move(idx_expr));
                node->bit_lsb = std::move(lsb_expr);
                node->is_plus_colon = is_plus_c;
                node->is_minus_colon = is_minus_c;
                return node;
            }
            std::string comp_op = "";
            if (match(TokenType::TOKEN_PLUS_EQUAL)) comp_op = "+=";
            else if (match(TokenType::TOKEN_MINUS_EQUAL)) comp_op = "-=";
            else if (match(TokenType::TOKEN_STAR_EQUAL)) comp_op = "*=";
            else if (match(TokenType::TOKEN_SLASH_EQUAL)) comp_op = "/=";
            else if (match(TokenType::TOKEN_PERCENT_EQUAL)) comp_op = "%=";
            else if (match(TokenType::TOKEN_AND_EQUAL)) comp_op = "&=";
            else if (match(TokenType::TOKEN_OR_EQUAL)) comp_op = "|=";
            else if (match(TokenType::TOKEN_XOR_EQUAL)) comp_op = "^=";
            else if (match(TokenType::TOKEN_SHL_EQUAL)) comp_op = "<<=";
            else if (match(TokenType::TOKEN_SHR_EQUAL)) comp_op = ">>=";
            else if (match(TokenType::TOKEN_ASHL_EQUAL)) comp_op = "<<<=";
            else if (match(TokenType::TOKEN_ASHR_EQUAL)) comp_op = ">>>=";
            if (!comp_op.empty()) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                auto node = std::make_unique<BlockingAssignNode>(ident, std::move(rhs), std::move(idx_expr));
                node->op = comp_op;
                node->bit_lsb = std::move(lsb_expr);
                node->is_plus_colon = is_plus_c;
                node->is_minus_colon = is_minus_c;
                node->bit_idx2 = std::move(idx_expr2);
                node->bit_lsb2 = std::move(lsb_expr2);
                node->is_plus_colon2 = is_plus_c2;
                node->is_minus_colon2 = is_minus_c2;
                node->extra_indices = std::move(extra_indices);
                return node;
            }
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
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after non-blocking assignment");
                if (lsb_expr || has_dim2 || !extra_indices.empty()) {
                    auto node = std::make_unique<NonBlockingAssignNode>(ident, std::move(rhs), intra_delay);
                    node->bit_idx = std::move(idx_expr);
                    node->bit_lsb = std::move(lsb_expr);
                    node->is_plus_colon = is_plus_c;
                    node->is_minus_colon = is_minus_c;
                    node->bit_idx2 = std::move(idx_expr2);
                    node->bit_lsb2 = std::move(lsb_expr2);
                    node->is_plus_colon2 = is_plus_c2;
                    node->is_minus_colon2 = is_minus_c2;
                    node->extra_indices = std::move(extra_indices);
                    if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                    return node;
                } else {
                    auto node = std::make_unique<MemAssignNode>(ident, std::move(idx_expr), std::move(rhs), true, intra_delay);
                    if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
                    return node;
                }
            }
        }

        if (match(TokenType::TOKEN_PLUS_PLUS)) {
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '++'");
            auto lhs_id = std::make_unique<IdentifierNode>(ident);
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto add = std::make_unique<BinaryOpNode>("+", std::move(lhs_id), std::move(one));
            return std::make_unique<BlockingAssignNode>(ident, std::move(add));
        }

        if (match(TokenType::TOKEN_MINUS_MINUS)) {
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after '--'");
            auto lhs_id = std::make_unique<IdentifierNode>(ident);
            auto one = std::make_unique<NumberNode>(1ULL, 32, false, true);
            auto sub = std::make_unique<BinaryOpNode>("-", std::move(lhs_id), std::move(one));
            return std::make_unique<BlockingAssignNode>(ident, std::move(sub));
        }

        {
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
            if (!comp_op.empty()) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                if (current_scope_var_types.count(ident) && get_enum_typedef(current_scope_var_types[ident]) != nullptr) {
                    throw std::runtime_error("Compound assignment to enum variable '" + ident + "' requires explicit cast per IEEE 1800-2023 6.19.4");
                }
                auto lhs_id = std::make_unique<IdentifierNode>(ident);
                auto op_expr = std::make_unique<BinaryOpNode>(comp_op, std::move(lhs_id), std::move(rhs));
                op_expr->is_compound_assign = true;
                return std::make_unique<BlockingAssignNode>(ident, std::move(op_expr));
            }
        }

        if (match(TokenType::TOKEN_EQUAL)) {
            uint64_t intra_delay = 0;
            bool has_intra_ev = false;
            EdgeType intra_edge = EdgeType::LEVEL;
            std::string intra_sig = "";
            parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

            auto rhs = parse_expression();
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after blocking assignment");
            std::string var_type = "";
            bool is_dyn = false;
            if (current_scope_var_types.count(ident)) {
                var_type = current_scope_var_types[ident];
            } else if (current_parsing_module) {
                for (const auto& s : current_parsing_module->signals) {
                    if (s.name == ident) {
                        var_type = s.type_name;
                        if (s.is_dynamic_array || s.is_queue || s.is_array) is_dyn = true;
                        break;
                    }
                }
                if (var_type.empty()) {
                    for (const auto& p : current_parsing_module->ports) {
                        if (p.name == ident) {
                            var_type = p.type_name;
                            if (p.is_dynamic_array || p.is_queue || p.is_array) is_dyn = true;
                            break;
                        }
                    }
                }
            }
            if (!var_type.empty() && get_enum_typedef(var_type) != nullptr) {
                if (dynamic_cast<NumberNode*>(rhs.get()) || dynamic_cast<BinaryOpNode*>(rhs.get())) {
                    throw std::runtime_error("Assigning numerical expression to enum variable '" + ident + "' without explicit cast is illegal per IEEE 1800-2023 6.19.3/6.19.4");
                }
            }
            if (is_dyn) {
                if (dynamic_cast<NumberNode*>(rhs.get()) || dynamic_cast<BinaryOpNode*>(rhs.get())) {
                    throw std::runtime_error("[CAS-DYN] Cannot assign scalar expression to array variable '" + ident + "' per IEEE 1800-2023 §7.5");
                }
            }
            auto node = std::make_unique<BlockingAssignNode>(ident, std::move(rhs), nullptr, intra_delay);
            if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
            return node;
        }

        if (match(TokenType::TOKEN_LE)) {
            if (in_final_procedure) {
                throw std::runtime_error("Nonblocking assignment '<=' is illegal in a final procedure per IEEE 1800-2023 section 9.2.3");
            }
            uint64_t intra_delay = 0;
            bool has_intra_ev = false;
            EdgeType intra_edge = EdgeType::LEVEL;
            std::string intra_sig = "";
            parse_intra_timing(intra_delay, has_intra_ev, intra_edge, intra_sig);

            auto rhs = parse_expression();
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after non-blocking assignment");
            auto node = std::make_unique<NonBlockingAssignNode>(ident, std::move(rhs), intra_delay);
            if (has_intra_ev) node->set_intra_event(intra_edge, std::move(intra_sig));
            return node;
        }

        bool is_rand_call = (ident == "randomize" || (ident.size() > 10 && ident.substr(ident.size() - 10) == ".randomize"));
        if (is_rand_call) {
            if (match(TokenType::TOKEN_LPAREN)) {
                if (current.type != TokenType::TOKEN_RPAREN) {
                    while (true) {
                        parse_expression();
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' in randomize call");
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
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after statement");
            std::unique_ptr<ExpressionNode> target_handle = nullptr;
            if (ident == "randomize" || ident == "this.randomize") {
                target_handle = std::make_unique<ThisNode>();
            } else {
                std::string obj_name = ident.substr(0, ident.size() - 10);
                target_handle = std::make_unique<IdentifierNode>(obj_name);
            }
            auto rcall = std::make_unique<RandomizeCallNode>(std::move(target_handle), std::move(inline_constraints));
            return std::make_unique<RandomizeStatementNode>(std::move(rcall));
        }

        std::vector<std::unique_ptr<ExpressionNode>> task_args;
        std::vector<std::string> task_arg_names;
        if (match(TokenType::TOKEN_LPAREN)) {
            auto parsed = parse_call_argument_list();
            task_args = std::move(parsed.args);
            task_arg_names = std::move(parsed.arg_names);
        }
        if (match(TokenType::TOKEN_DOT)) {
            std::string chained = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
            while (true) {
                if (match(TokenType::TOKEN_LPAREN)) {
                    auto parsed_sub = parse_call_argument_list();
                } else if (match(TokenType::TOKEN_LBRACKET)) {
                    parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in index select");
                }
                if (match(TokenType::TOKEN_DOT)) {
                    chained += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
                    continue;
                }
                break;
            }
            if (match(TokenType::TOKEN_EQUAL)) {
                auto rhs = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assignment");
                return std::make_unique<BlockingAssignNode>(ident + "." + chained, std::move(rhs));
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after statement");
            return std::make_unique<TaskCallNode>(ident + "." + chained, std::move(task_args));
        }
        std::unique_ptr<ExpressionNode> with_expr = nullptr;
        if (match(TokenType::TOKEN_WITH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
            with_expr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing with expression");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after statement");
        return std::make_unique<TaskCallNode>(ident, std::move(task_args), "", std::move(task_arg_names), std::move(with_expr));
    }

    std::string loc = current.filename.empty() 
        ? ("line " + std::to_string(current.line)) 
        : (current.filename + ":" + std::to_string(current.line));
    throw std::runtime_error(loc + ": error: Unexpected statement beginning with '" + current.text + "'");
}

