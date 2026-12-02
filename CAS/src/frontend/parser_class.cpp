#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::unique_ptr<ClassNode> Parser::parse_class(bool is_interface_class, bool is_abstract) {
    expect(TokenType::TOKEN_CLASS, "Expected 'class'");
    std::string class_name = current.text;
    if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_SEMAPHORE || current.type == TokenType::TOKEN_MAILBOX) {
        advance();
    } else {
        expect(TokenType::TOKEN_IDENTIFIER, "Expected class name");
    }

    auto cls = std::make_unique<ClassNode>(class_name);
    cls->defined_in_file = current.filename;
    cls->compilation_unit_id = current_compilation_unit_id;
    cls->is_interface_class = is_interface_class;
    cls->is_abstract = is_abstract;
    cls->time_unit = !global_timeunit_val.empty() ? global_timeunit_val : Lexer::global_time_unit_str;
    cls->time_precision = !global_timeprec_val.empty() ? global_timeprec_val : Lexer::global_time_precision_str;
    std::vector<std::string> local_class_typedef_names;
    ClassNode* prev_cls = current_parsing_class;
    current_parsing_class = cls.get();

    if (match(TokenType::TOKEN_HASH)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in class parameter list");
        cls->is_parameterized = true;
        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
            if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
                advance();
            }
            bool is_type_param = false;
            if (current.type == TokenType::TOKEN_TYPE || current.text == "type") {
                is_type_param = true;
                advance();
            }
            std::string ptype = "";
            if (current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
                current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_REG ||
                current.type == TokenType::TOKEN_WIRE ||
                (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || is_type_identifier(current.text)))) {
                ptype = current.text;
                advance();
            } else if (!is_type_param && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
                ptype = current.text;
                advance();
                ptype += current.text;
                advance();
                ptype += current.text;
                advance();
            } else if (!is_type_param && current.type == TokenType::TOKEN_IDENTIFIER && (peek_token().type == TokenType::TOKEN_IDENTIFIER || peek_token().type == TokenType::TOKEN_LBRACKET)) {
                ptype = current.text;
                advance();
            }
            std::unique_ptr<ExpressionNode> p_msb = nullptr;
            std::unique_ptr<ExpressionNode> p_lsb = nullptr;
            bool p_has_range = false;
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_RBRACKET)) {
                    continue;
                }
                p_has_range = true;
                p_msb = parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    p_lsb = parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
            }
            std::string pname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (!match(TokenType::TOKEN_RBRACKET)) {
                    parse_expression();
                    if (match(TokenType::TOKEN_COLON)) parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter dimensions");
                }
            }
            std::unique_ptr<ExpressionNode> pexpr = nullptr;
            if (match(TokenType::TOKEN_EQUAL)) {
                if (is_type_param) {
                    if (current.type == TokenType::TOKEN_VIRTUAL) {
                        advance(); // consume 'virtual'
                        if (current.type == TokenType::TOKEN_INTERFACE) advance();
                        std::string virt_type = current.text;
                        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                        while (match(TokenType::TOKEN_COLON_COLON)) {
                            virt_type += "::" + current.text;
                            if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                        }
                        pexpr = std::make_unique<IdentifierNode>("virtual " + virt_type);
                    } else if (current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
                        current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_REG ||
                        current.type == TokenType::TOKEN_WIRE ||
                        (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || is_type_identifier(current.text)))) {
                        std::string def_type = current.text;
                        advance();
                        while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_COLON_COLON || current.type == TokenType::TOKEN_HASH || current.type == TokenType::TOKEN_LBRACKET) {
                            if (match(TokenType::TOKEN_LBRACKET)) {
                                def_type += "[";
                                parse_expression();
                                if (match(TokenType::TOKEN_COLON)) parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in type parameter indexing");
                                def_type += "]";
                            } else if (match(TokenType::TOKEN_HASH)) {
                                def_type += "#";
                                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in type parameter default");
                                def_type += "(";
                                int paren_depth = 1;
                                while (paren_depth > 0 && current.type != TokenType::TOKEN_EOF) {
                                    if (current.type == TokenType::TOKEN_LPAREN) paren_depth++;
                                    else if (current.type == TokenType::TOKEN_RPAREN) {
                                        paren_depth--;
                                        if (paren_depth == 0) {
                                            advance();
                                            break;
                                        }
                                    }
                                    def_type += current.text;
                                    advance();
                                }
                                def_type += ")";
                            } else {
                                advance();
                                def_type += "::" + current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' or '::' in type parameter");
                            }
                        }
                        pexpr = std::make_unique<IdentifierNode>(def_type);
                    } else {
                        pexpr = parse_expression();
                    }
                } else {
                    pexpr = parse_expression();
                }
            }
            ParameterDef pdef(pname, std::move(pexpr));
            pdef.type_name = is_type_param ? "type" : ptype;
            pdef.msb_expr = std::move(p_msb);
            pdef.lsb_expr = std::move(p_lsb);
            pdef.has_range = p_has_range;
            cls->parameters.push_back(std::move(pdef));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing class parameter list");
    }

    if (is_interface_class) {
        if (match(TokenType::TOKEN_EXTENDS)) {
            while (true) {
                std::string parent_iface = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected interface class name after 'extends'");
                while (match(TokenType::TOKEN_COLON_COLON)) {
                    parent_iface += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected interface class name after '::'");
                }
                if (match(TokenType::TOKEN_HASH)) {
                    parent_iface += "#(";
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in extended interface parameter list");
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
                        parent_iface += current.text;
                        advance();
                    }
                    parent_iface += ")";
                }
                cls->extended_interfaces.push_back(parent_iface);
                std::string base_parent = parent_iface;
                auto hash_pos = base_parent.find('#');
                if (hash_pos != std::string::npos) base_parent = base_parent.substr(0, hash_pos);
                ClassNode* p_cls = find_class(base_parent);
                if (p_cls) {
                    for (const auto& kv : p_cls->simple_typedefs) {
                        cls->simple_typedefs[kv.first] = kv.second;
                        simple_typedef_map[kv.first] = kv.second;
                        local_class_typedef_names.push_back(kv.first);
                    }
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
        }
        if (match(TokenType::TOKEN_IMPLEMENTS)) {
            throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + class_name + "' cannot use 'implements' clause per IEEE 1800-2023 section 8.26");
        }
    } else {
        std::string base_class_name = "";
        if (match(TokenType::TOKEN_EXTENDS)) {
            base_class_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected base class name after 'extends'");
            while (match(TokenType::TOKEN_COLON_COLON)) {
                base_class_name += "::" + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected class name after '::'");
            }
            cls->base_class_name = base_class_name;
            ClassNode* b_cls = find_class(base_class_name);
            if (b_cls) {
                for (const auto& kv : b_cls->simple_typedefs) {
                    cls->simple_typedefs[kv.first] = kv.second;
                    simple_typedef_map[kv.first] = kv.second;
                    local_class_typedef_names.push_back(kv.first);
                }
            }
            if (match(TokenType::TOKEN_HASH)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in base class parameter list");
                int pdepth = 1;
                while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                    else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                    advance();
                }
            }
            if (match(TokenType::TOKEN_LPAREN)) {
                if (current.type != TokenType::TOKEN_RPAREN) {
                    while (true) {
                        cls->base_constructor_args.push_back(parse_expression());
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing base class constructor arguments");
            }
        }
        if (match(TokenType::TOKEN_IMPLEMENTS)) {
            while (true) {
                std::string iface_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected interface class name after 'implements'");
                while (match(TokenType::TOKEN_COLON_COLON)) {
                    iface_name += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected interface class name after '::'");
                }
                if (is_forward_interface_class(iface_name) && !find_class(iface_name)) {
                    throw std::runtime_error("Implementing forward-declared interface class '" + iface_name + "' before its definition is illegal per IEEE 1800-2023 8.26.4");
                }
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in implemented interface parameter list");
                    int pdepth = 1;
                    while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                        else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                        advance();
                    }
                }
                cls->implemented_interfaces.push_back(iface_name);
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
        }
    }
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after class name");

    while (current.type != TokenType::TOKEN_ENDCLASS && current.type != TokenType::TOKEN_EOF) {
        if (current.type == TokenType::TOKEN_CLASS || (current.type == TokenType::TOKEN_INTERFACE && peek_token().type == TokenType::TOKEN_CLASS)) {
            bool is_nested_iface = false;
            if (current.type == TokenType::TOKEN_INTERFACE) {
                is_nested_iface = true;
                advance();
            }
            auto nested_cls = parse_class(is_nested_iface);
            if (nested_cls) {
                std::shared_ptr<ClassNode> snested = std::move(nested_cls);
                class_map[snested->name] = snested;
                class_map[class_name + "::" + snested->name] = snested;
                global_classes.push_back(snested);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_TYPEDEF) {
            auto td = parse_typedef();
            if (td) {
                cls->simple_typedefs[td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
                local_class_typedef_names.push_back(td->type_name);
                simple_typedef_map[class_name + "::" + td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
                if (current_parsing_module) {
                    current_parsing_module->simple_typedefs[class_name + "::" + td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
                    current_parsing_module->typedefs.push_back(std::move(td));
                } else {
                    global_typedefs.push_back(std::move(td));
                }
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
            bool is_local = (current.type == TokenType::TOKEN_LOCALPARAM);
            advance();
            bool is_type_param = false;
            if (current.type == TokenType::TOKEN_TYPE || current.text == "type") {
                is_type_param = true;
                advance();
            }
            if (is_type_param) {
                while (true) {
                    std::string pname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in type parameter assignment");
                    std::string def_type = current.text;
                    if (current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_LOGIC ||
                        current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_REG ||
                        current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_IDENTIFIER) {
                        advance();
                        while (current.type == TokenType::TOKEN_COLON_COLON || current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_HASH) {
                            if (match(TokenType::TOKEN_COLON_COLON) || match(TokenType::TOKEN_DOT)) {
                                def_type += "." + current.text;
                                if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                            } else if (match(TokenType::TOKEN_HASH)) {
                                expect(TokenType::TOKEN_LPAREN, "Expected '('");
                                int pdepth = 1;
                                while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                                    if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                                    else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                                    advance();
                                }
                            }
                        }
                    }
                    cls->parameters.push_back(ParameterDef(pname, std::make_unique<IdentifierNode>(def_type), is_local, "type"));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after type parameter declaration");
                continue;
            }
            bool has_type = false;
            std::string ptype = "";
            while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || 
                   current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_INTEGER ||
                   current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED || 
                   current.type == TokenType::TOKEN_BIT ||
                   (!has_type && is_type_identifier(current.text)) ||
                   (!has_type && current.type == TokenType::TOKEN_IDENTIFIER && (peek_token().type == TokenType::TOKEN_COLON_COLON || peek_token().type == TokenType::TOKEN_IDENTIFIER))) {
                has_type = true;
                if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
                    ptype = current.text;
                    advance();
                    ptype += current.text;
                    advance();
                    ptype += current.text;
                    advance();
                } else {
                    if (ptype.empty()) ptype = current.text;
                    advance();
                }
                while (current.type == TokenType::TOKEN_LBRACKET) {
                    advance();
                    parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                }
            }
            while (match(TokenType::TOKEN_LBRACKET)) {
                parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
            }
            while (true) {
                std::string pname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    if (match(TokenType::TOKEN_RBRACKET)) continue;
                    if (match(TokenType::TOKEN_DOLLAR)) {
                        if (match(TokenType::TOKEN_COLON)) parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in queue parameter dimension");
                        continue;
                    }
                    if (current.type == TokenType::TOKEN_INTEGER ||
                        (current.type == TokenType::TOKEN_IDENTIFIER &&
                         (current.text == "int" || current.text == "byte" || current.text == "shortint" ||
                          current.text == "longint" || current.text == "string"))) {
                        advance();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array parameter dimension");
                        continue;
                    }
                    parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                }
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in parameter assignment");
                auto val_expr = parse_expression();
                cls->parameters.push_back(ParameterDef(pname, std::move(val_expr), is_local, ptype));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
            continue;
        }
        if (current.type == TokenType::TOKEN_SPECIFY) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside class per IEEE 1800-2023 section 32");
        }
        if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
            current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: timing check system task '" + current.text + "' is not permitted inside class per IEEE 1800-2023 section 31.8 & 32.7");
        }
        if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
            current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: severity system task '" + current.text + "' is not permitted directly in class body per IEEE 1800-2023 section 20.10");
        }
        bool is_pure = false;
        bool is_virt = false;
        bool is_stat = false;
        bool is_ext = false;

        while (true) {
            if (match(TokenType::TOKEN_EXTERN)) {
                is_ext = true;
            } else if (match(TokenType::TOKEN_PURE)) {
                is_pure = true;
            } else if (match(TokenType::TOKEN_VIRTUAL)) {
                is_virt = true;
            } else if (match(TokenType::TOKEN_STATIC)) {
                is_stat = true;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "protected" || current.text == "local" || current.text == "const")) {
                advance();
            } else {
                break;
            }
        }

        if (current.type != TokenType::TOKEN_CONSTRAINT && is_pure && !is_virt) {
            throw std::runtime_error("[CAS-DTINPCIL] Expected 'virtual' after 'pure' per IEEE 1800-2023 section 8.26");
        }
        if (current.type != TokenType::TOKEN_CONSTRAINT && is_ext && is_pure) {
            throw std::runtime_error("[CAS-DTINPCIL] Method cannot be declared both 'pure' and 'extern' per IEEE 1800-2023 section 8.24");
        }

        if (current.type == TokenType::TOKEN_FUNCTION) {
            advance();
            if (is_interface_class && (!is_pure || !is_virt)) {
                throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + class_name + "' can only contain pure virtual method declarations per IEEE 1800-2023 section 8.26");
            }
            if (is_pure && !is_interface_class && !cls->is_abstract) {
                throw std::runtime_error("[CAS-DTINPCIL] Pure virtual method can only be declared inside a virtual class or interface class per IEEE 1800-2023 section 8.21");
            }
            auto fn = parse_function(is_pure, is_ext);
            if (fn) {
                if (is_interface_class && fn->name == "new") {
                    throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + class_name + "' cannot define constructor 'new' per IEEE 1800-2023 section 8.26");
                }
                fn->is_pure = is_pure;
                fn->is_extern = is_ext;
                fn->has_body = !is_pure && !is_ext;
                fn->is_virtual = is_virt;
                fn->is_static = is_stat || fn->is_static;
                if (!fn->is_static) fn->is_automatic = true;
                cls->add_function(std::move(fn));
            }
            continue;
        } else if (current.type == TokenType::TOKEN_TASK) {
            advance();
            if (is_interface_class && (!is_pure || !is_virt)) {
                throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + class_name + "' can only contain pure virtual method declarations per IEEE 1800-2023 section 8.26");
            }
            if (is_pure && !is_interface_class && !cls->is_abstract) {
                throw std::runtime_error("[CAS-DTINPCIL] Pure virtual method can only be declared inside a virtual class or interface class per IEEE 1800-2023 section 8.21");
            }
            auto t = parse_task(is_pure, is_ext);
            if (t) {
                t->is_pure = is_pure;
                t->is_extern = is_ext;
                t->has_body = !is_pure && !is_ext;
                t->is_virtual = is_virt;
                t->is_static = is_stat || t->is_static;
                if (!t->is_static) t->is_automatic = true;
                cls->add_task(std::move(t));
            }
            continue;
        }

        if (is_interface_class) {
            throw std::runtime_error("[CAS-DTINPCIL] Interface class '" + class_name + "' can only contain pure virtual method declarations per IEEE 1800-2023 section 8.26");
        }
        if (current.type == TokenType::TOKEN_CONSTRAINT) {
            advance();
            if (match(TokenType::TOKEN_STATIC)) {
                // static constraint
            }
            std::string cname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected constraint name");
            if (match(TokenType::TOKEN_SEMICOLON)) {
                // External / pure constraint prototype (§18.5.1)
                auto cb = std::make_unique<ConstraintBlockNode>(cname, std::vector<std::unique_ptr<ExpressionNode>>());
                cb->is_extern = is_ext;
                cb->is_pure = is_pure;
                cb->has_body = false;
                cls->add_constraint(std::move(cb));
                continue;
            }
            expect(TokenType::TOKEN_LBRACE, "Expected '{' after constraint name");
            std::vector<std::unique_ptr<ExpressionNode>> exprs;
            std::function<void(std::vector<std::unique_ptr<ExpressionNode>>&)> parse_constraint_item =
                [&](std::vector<std::unique_ptr<ExpressionNode>>& out_exprs) {
                    if (match(TokenType::TOKEN_SEMICOLON)) return;
                    if (match(TokenType::TOKEN_SOLVE)) {
                        std::vector<std::string> before_vars;
                        while (current.type != TokenType::TOKEN_BEFORE && current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                            if (current.type == TokenType::TOKEN_IDENTIFIER) before_vars.push_back(current.text);
                            advance();
                        }
                        std::vector<std::string> after_vars;
                        if (match(TokenType::TOKEN_BEFORE)) {
                            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                                if (current.type == TokenType::TOKEN_IDENTIFIER) after_vars.push_back(current.text);
                                advance();
                            }
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                        for (const auto& v : before_vars) {
                            if (cls->is_randc_property(v)) throw std::runtime_error("randc variable '" + v + "' cannot be specified in solve...before constraint per IEEE 1800-2023 18.5.10");
                        }
                        for (const auto& v : after_vars) {
                            if (cls->is_randc_property(v)) throw std::runtime_error("randc variable '" + v + "' cannot be specified in solve...before constraint per IEEE 1800-2023 18.5.10");
                        }
                        return;
                    }
                    if (current.type == TokenType::TOKEN_DISABLE) {
                        advance();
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
                    if (match(TokenType::TOKEN_SOFT)) {
                            parse_expression();
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                        return;
                    }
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
                    bool is_soft_c = false;
                    if (match(TokenType::TOKEN_SOFT)) {
                        is_soft_c = true;
                    }
                    if (match(TokenType::TOKEN_FOREACH)) {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'foreach' in constraint");
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing foreach in constraint");
                        if (match(TokenType::TOKEN_LBRACE)) {
                            while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                                parse_constraint_item(out_exprs);
                            }
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing foreach constraint block");
                        } else {
                            parse_constraint_item(out_exprs);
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
                                parse_constraint_item(then_exprs);
                            }
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing constraint if-block");
                        } else {
                            parse_constraint_item(then_exprs);
                        }
                        std::vector<std::unique_ptr<ExpressionNode>> else_exprs;
                        if (match(TokenType::TOKEN_ELSE)) {
                            if (match(TokenType::TOKEN_LBRACE)) {
                                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                                    parse_constraint_item(else_exprs);
                                }
                                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing constraint else-block");
                            } else {
                                parse_constraint_item(else_exprs);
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
                                parse_constraint_item(imp_exprs);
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
                            parse_constraint_item(imp_exprs);
                            for (auto& ie : imp_exprs) {
                                auto true_node = std::make_unique<NumberNode>(1, 1, 0);
                                auto tern = std::make_unique<TernaryOpNode>(expr ? expr->clone() : nullptr, std::move(ie), std::move(true_node));
                                out_exprs.push_back(std::move(tern));
                            }
                            return;
                        }
                    }

                    if (match(TokenType::TOKEN_DIST)) {
                        if (auto id = dynamic_cast<IdentifierNode*>(expr.get())) {
                            if (cls->is_randc_property(id->name)) {
                                throw std::runtime_error("randc variable '" + id->name + "' cannot be used in dist expression per IEEE 1800-2023 18.5.4");
                            }
                        }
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

                    if (is_soft_c && expr) {
                        std::function<void(ExpressionNode*)> check_soft_randc = [&](ExpressionNode* e) {
                            if (!e) return;
                            if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                                if (cls->is_randc_property(id->name)) {
                                    throw std::runtime_error("soft constraint cannot be applied to randc variable '" + id->name + "' per IEEE 1800-2023 18.5.14");
                                }
                            } else if (auto bin = dynamic_cast<BinaryOpNode*>(e)) {
                                check_soft_randc(bin->lhs.get());
                                check_soft_randc(bin->rhs.get());
                            } else if (auto un = dynamic_cast<UnaryOpNode*>(e)) {
                                check_soft_randc(un->operand.get());
                            }
                        };
                        check_soft_randc(expr.get());
                    }

                    if (expr) {
                        out_exprs.push_back(std::move(expr));
                    }
                    match(TokenType::TOKEN_SEMICOLON);
                };

            while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                parse_constraint_item(exprs);
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing constraint block");
            cls->add_constraint(std::make_unique<ConstraintBlockNode>(cname, std::move(exprs)));
            continue;
        } else if (is_virt && current.type != TokenType::TOKEN_FUNCTION && current.type != TokenType::TOKEN_TASK) {
            std::string iface_name = "";
            std::string modport_name = "";
            if (current.type == TokenType::TOKEN_IDENTIFIER || is_interface_type(current.text)) {
                iface_name = current.text;
                advance();
                if (match(TokenType::TOKEN_DOT)) {
                    modport_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected modport name after '.'");
                }
            }
            while (true) {
                std::string var_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected virtual interface variable name");
                std::vector<std::pair<std::unique_ptr<ExpressionNode>, std::unique_ptr<ExpressionNode>>> unpacked_dims;
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                    } else {
                        r = std::make_unique<NumberNode>(0, 32);
                        l = std::make_unique<BinaryOpNode>("-", std::move(l), std::make_unique<NumberNode>(1, 32));
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    unpacked_dims.push_back({std::move(l), std::move(r)});
                }
                std::unique_ptr<ExpressionNode> init_expr = nullptr;
                if (match(TokenType::TOKEN_EQUAL)) {
                    init_expr = parse_expression();
                }
                ClassMemberVar mvar;
                mvar.name = var_name;
                mvar.width = 64;
                mvar.is_signed = false;
                mvar.is_virtual_interface = true;
                mvar.interface_name = iface_name;
                mvar.modport_name = modport_name;
                mvar.unpacked_dimensions = std::move(unpacked_dims);
                mvar.default_expr = std::move(init_expr);
                cls->add_member_var(std::move(mvar));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after virtual interface declaration");
            continue;
        } else if (current.type == TokenType::TOKEN_ENUM) {
            advance(); // consume 'enum'
            uint32_t e_width = 32;
            bool e_signed = true;
            std::string e_base = "int";
            if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
                e_signed = true; advance();
            } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
                e_signed = false; advance();
            }

            if (current.type == TokenType::TOKEN_INTEGER) {
                e_width = 32; e_base = "integer"; advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int") {
                e_width = 32; e_base = "int"; advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "byte") {
                e_width = 8; e_base = "byte"; advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortint") {
                e_width = 16; e_base = "shortint"; advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "longint") {
                e_width = 64; e_base = "longint"; advance();
            } else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_REG) {
                e_base = current.text; e_width = 1; e_signed = false; advance();
            }

            if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
                e_signed = true; advance();
            } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
                e_signed = false; advance();
            }

            if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb_e = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                auto lsb_e = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                try {
                    uint64_t m = eval_const_expr(msb_e.get());
                    uint64_t l = eval_const_expr(lsb_e.get());
                    e_width = (m >= l) ? (m - l + 1) : (l - m + 1);
                } catch (...) {}
            }

            expect(TokenType::TOKEN_LBRACE, "Expected '{' in enum declaration");
            auto enum_node = std::make_shared<EnumTypeNode>();
            enum_node->base_width = e_width;
            enum_node->is_signed = e_signed;
            enum_node->base_type_name = e_base;
            uint64_t current_val = 0;
            uint64_t current_bval = 0;

            while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                std::string member_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected enum member name");
                if (match(TokenType::TOKEN_EQUAL)) {
                    auto val_e = parse_expression();
                    current_val = eval_const_expr(val_e.get());
                    current_bval = 0;
                }
                LogicVal mval(e_width, current_val, current_bval);
                enum_node->members.push_back({member_name, mval});
                ParameterDef pdef;
                pdef.name = member_name;
                pdef.default_expr = std::make_unique<NumberNode>(mval.aval, mval.bval, e_width);
                cls->parameters.push_back(std::move(pdef));
                cls->param_values[member_name] = current_val;
                current_val++;
                current_bval = 0;
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing enum member list");

            std::string anon_name = "__anon_enum_" + std::to_string(anon_struct_counter++);
            typedef_map[anon_name] = enum_node;

            while (true) {
                std::string var_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected member variable name");
                std::unique_ptr<ExpressionNode> def_val = nullptr;
                if (match(TokenType::TOKEN_EQUAL)) {
                    def_val = parse_expression();
                }
                ClassMemberVar mvar;
                mvar.name = var_name;
                mvar.width = e_width;
                mvar.is_signed = e_signed;
                mvar.type_name = anon_name;
                mvar.default_expr = std::move(def_val);
                cls->add_member_var(std::move(mvar));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after member variable declaration");
            continue;
        } else {
            bool is_rand = false;
            bool is_randc = false;
            if (match(TokenType::TOKEN_RAND)) {
                is_rand = true;
            } else if (match(TokenType::TOKEN_RANDC)) {
                is_randc = true;
            }

            auto is_param_type = [&](const std::string& name) -> bool {
                for (const auto& p : cls->parameters) {
                    if (p.name == name) return true;
                }
                return false;
            };

            bool is_bare_unsigned = (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned"));
            bool is_bare_signed = (current.type == TokenType::TOKEN_SIGNED);
            if (is_bare_unsigned || is_bare_signed ||
                current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
                current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
                current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_STRING ||
                current.type == TokenType::TOKEN_REAL || current.type == TokenType::TOKEN_SHORTREAL ||
                (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "string" || current.text == "real" || current.text == "shortreal" || current.text == "void" || (is_type_identifier(current.text) && !is_class(current.text) && !is_known_class(current.text)) || is_param_type(current.text)))) {
                std::string member_type_name = current.text;
                bool is_s = (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint")));
                if (is_bare_unsigned) {
                    member_type_name = "int";
                    is_s = false;
                    advance();
                    if (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int")) advance();
                } else if (is_bare_signed) {
                    member_type_name = "int";
                    is_s = true;
                    advance();
                    if (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int")) advance();
                } else {
                    advance();
                }
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in type specialization");
                    int pdepth = 1;
                    while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                        else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                        advance();
                    }
                }
                if (match(TokenType::TOKEN_SIGNED)) {
                    is_s = true;
                } else if (match(TokenType::TOKEN_UNSIGNED)) {
                    is_s = false;
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned") {
                    is_s = false;
                    advance();
                }
                uint32_t width = 1;
                if (member_type_name == "int" || member_type_name == "integer") width = 32;
                else if (member_type_name == "byte") width = 8;
                else if (member_type_name == "shortint") width = 16;
                else if (member_type_name == "longint" || member_type_name == "real" || member_type_name == "shortreal") width = 64;
                else if (is_s) width = 32;
                std::unique_ptr<ExpressionNode> mvar_msb = nullptr;
                std::unique_ptr<ExpressionNode> mvar_lsb = nullptr;
                if (match(TokenType::TOKEN_LBRACKET)) {
                    auto msb = parse_expression();
                    expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                    auto lsb = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                    auto msb_n = dynamic_cast<NumberNode*>(msb.get());
                    auto lsb_n = dynamic_cast<NumberNode*>(lsb.get());
                    if (msb_n && lsb_n) {
                        width = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
                    }
                    mvar_msb = std::move(msb);
                    mvar_lsb = std::move(lsb);
                }
                while (true) {
                    std::string var_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member variable name");
                    bool is_dyn = false;
                    bool is_queue = false;
                    std::unique_ptr<ExpressionNode> q_bound = nullptr;
                    bool is_assoc = false;
                    std::string assoc_key_type = "";
                    std::vector<std::pair<std::unique_ptr<ExpressionNode>, std::unique_ptr<ExpressionNode>>> mvar_unpacked;
                    while (current.type == TokenType::TOKEN_REP_CONSEC || current.type == TokenType::TOKEN_LBRACKET) {
                        if (match(TokenType::TOKEN_REP_CONSEC)) {
                            is_assoc = true;
                            assoc_key_type = "*";
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                        } else if (match(TokenType::TOKEN_LBRACKET)) {
                            if (match(TokenType::TOKEN_DOLLAR)) {
                                is_queue = true;
                                if (match(TokenType::TOKEN_COLON)) {
                                    q_bound = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else if (match(TokenType::TOKEN_RBRACKET)) {
                                is_dyn = true;
                            } else if (match(TokenType::TOKEN_STAR)) {
                                is_assoc = true;
                                assoc_key_type = "*";
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else if (current.type == TokenType::TOKEN_STRING || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "string" || is_type_identifier(current.text)))) {
                                is_assoc = true;
                                assoc_key_type = current.text;
                                advance();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else {
                                auto d_msb = parse_expression();
                                std::unique_ptr<ExpressionNode> d_lsb = nullptr;
                                if (match(TokenType::TOKEN_COLON)) {
                                    d_lsb = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                                mvar_unpacked.push_back({std::move(d_msb), std::move(d_lsb)});
                            }
                        }
                    }
                    std::unique_ptr<ExpressionNode> def_val = nullptr;
                    if (match(TokenType::TOKEN_EQUAL)) {
                        def_val = parse_expression();
                    }
                    ClassMemberVar mvar;
                    mvar.name = var_name;
                    mvar.width = width;
                    mvar.is_signed = is_s;
                    mvar.is_dynamic_array = is_dyn;
                    mvar.is_queue = is_queue;
                    mvar.queue_bound_expr = std::move(q_bound);
                    mvar.is_associative_array = is_assoc;
                    mvar.assoc_key_type = assoc_key_type;
                    mvar.type_name = member_type_name;
                    mvar.default_expr = std::move(def_val);
                    mvar.is_rand = is_rand;
                    mvar.is_randc = is_randc;
                    mvar.is_static = is_stat;
                    mvar.unpacked_dimensions = std::move(mvar_unpacked);
                    if (mvar_msb) mvar.msb_expr = mvar_msb->clone();
                    if (mvar_lsb) mvar.lsb_expr = mvar_lsb->clone();
                    cls->add_member_var(std::move(mvar));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after member variable declaration");
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && (is_class(current.text) || is_known_class(current.text) || (peek_token().type == TokenType::TOKEN_COLON_COLON && (is_class(current.text + "::" + peek_token_n(2).text) || is_known_class(current.text + "::" + peek_token_n(2).text))))) {
                std::string class_type = current.text;
                advance();
                while (match(TokenType::TOKEN_COLON_COLON)) {
                    class_type += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
                }
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in class parameter specialization");
                    int pdepth = 1;
                    while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                        if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                        else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                        advance();
                    }
                }
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing net delay");
                    } else {
                        parse_expression();
                    }
                }
                while (true) {
                    std::string var_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected member variable name");
                    std::vector<std::pair<std::unique_ptr<ExpressionNode>, std::unique_ptr<ExpressionNode>>> mvar_unpacked;
                    bool is_dyn = false;
                    bool is_queue = false;
                    std::unique_ptr<ExpressionNode> q_bound = nullptr;
                    bool is_assoc = false;
                    std::string assoc_key_type = "";
                    while (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_REP_CONSEC) {
                        if (match(TokenType::TOKEN_REP_CONSEC)) {
                            is_assoc = true;
                            assoc_key_type = "*";
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                        } else if (match(TokenType::TOKEN_LBRACKET)) {
                            if (match(TokenType::TOKEN_DOLLAR)) {
                                is_queue = true;
                                if (match(TokenType::TOKEN_COLON)) {
                                    q_bound = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else if (match(TokenType::TOKEN_RBRACKET)) {
                                is_dyn = true;
                            } else if (match(TokenType::TOKEN_STAR)) {
                                is_assoc = true;
                                assoc_key_type = "*";
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else if (current.type == TokenType::TOKEN_STRING || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "string" || is_type_identifier(current.text)))) {
                                is_assoc = true;
                                assoc_key_type = current.text;
                                advance();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            } else {
                                auto d_msb = parse_expression();
                                std::unique_ptr<ExpressionNode> d_lsb = nullptr;
                                if (match(TokenType::TOKEN_COLON)) {
                                    d_lsb = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                                mvar_unpacked.push_back({std::move(d_msb), std::move(d_lsb)});
                            }
                        }
                    }
                    std::unique_ptr<ExpressionNode> def_val = nullptr;
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        def_val = parse_expression();
                    }
                    ClassMemberVar mvar;
                    mvar.name = var_name;
                    mvar.width = 64;
                    mvar.is_signed = false;
                    mvar.is_rand = is_rand;
                    mvar.is_randc = is_randc;
                    mvar.is_static = is_stat;
                    mvar.is_class_handle = true;
                    mvar.is_dynamic_array = is_dyn;
                    mvar.is_queue = is_queue;
                    mvar.queue_bound_expr = std::move(q_bound);
                    mvar.is_associative_array = is_assoc;
                    mvar.assoc_key_type = assoc_key_type;
                    mvar.class_type_name = class_type;
                    mvar.default_expr = std::move(def_val);
                    mvar.unpacked_dimensions = std::move(mvar_unpacked);
                    cls->add_member_var(std::move(mvar));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after member handle declaration");
            } else {
                advance();
            }
        }
    }
    expect(TokenType::TOKEN_ENDCLASS, "Expected 'endclass'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            if (!cls->name.empty() && current.text != cls->name) {
                throw std::runtime_error("End label '" + current.text + "' does not match class name '" + cls->name + "'");
            }
            advance();
        }
    }
    match(TokenType::TOKEN_SEMICOLON);
    for (const auto& tname : local_class_typedef_names) {
        simple_typedef_map.erase(tname);
        if (current_parsing_module) {
            current_parsing_module->simple_typedefs.erase(tname);
        }
    }
    current_parsing_class = prev_cls;
    return cls;
}

std::string Parser::parse_class_type_and_specialize() {
    std::string base_name = current.text;
    auto hash_idx = base_name.find('#');
    if (hash_idx != std::string::npos) {
        base_name = base_name.substr(0, hash_idx);
        while (!base_name.empty() && std::isspace(base_name.back())) base_name.pop_back();
    }
    advance();
    while (current.type == TokenType::TOKEN_COLON_COLON && (is_class(base_name + "::" + peek_token().text) || is_known_class(base_name + "::" + peek_token().text))) {
        advance();
        base_name += "::" + current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
    }

    ClassNode* base_cls = find_class(base_name);

    if (!base_cls) {
        if (match(TokenType::TOKEN_HASH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in class specialization");
            int pdepth = 1;
            while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                advance();
            }
        }
        return base_name;
    }

    if (!match(TokenType::TOKEN_HASH)) {
        if (!base_cls->is_parameterized) {
            return base_name;
        }
        std::unordered_map<std::string, uint64_t> resolved;
        for (const auto& p : base_cls->parameters) {
            if (p.default_expr) resolved[p.name] = eval_const_expr(p.default_expr.get());
            else resolved[p.name] = 0;
        }
        std::string canon_name = base_name + "#(";
        for (size_t i = 0; i < base_cls->parameters.size(); ++i) {
            if (i > 0) canon_name += ",";
            canon_name += std::to_string(resolved[base_cls->parameters[i].name]);
        }
        canon_name += ")";

        if (class_map.find(canon_name) == class_map.end()) {
            auto spec_cls = std::make_unique<ClassNode>(canon_name, base_cls->base_class_name);
            spec_cls->template_class_name = base_name;
            spec_cls->param_values = resolved;
            spec_cls->is_parameterized = false;
            spec_cls->parameters = base_cls->parameters;

            for (const auto& mv : base_cls->member_vars) {
                ClassMemberVar smv;
                smv.name = mv.name;
                smv.is_signed = mv.is_signed;
                smv.is_rand = mv.is_rand;
                smv.is_randc = mv.is_randc;
                smv.is_static = mv.is_static;
                if (mv.default_expr) smv.default_expr = mv.default_expr->clone();
                if (mv.msb_expr && mv.lsb_expr) {
                    uint64_t m = eval_const_expr_with_params(mv.msb_expr.get(), resolved);
                    uint64_t l = eval_const_expr_with_params(mv.lsb_expr.get(), resolved);
                    smv.msb_expr = std::make_unique<NumberNode>(m, 32);
                    smv.lsb_expr = std::make_unique<NumberNode>(l, 32);
                    smv.width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                } else {
                    smv.width = mv.width;
                }
                spec_cls->add_member_var(std::move(smv));
            }

            for (const auto& fn : base_cls->functions) {
                auto sfn = std::make_unique<FunctionNode>();
                sfn->name = fn->name;
                sfn->is_automatic = fn->is_automatic;
                sfn->is_virtual = fn->is_virtual;
                sfn->is_static = fn->is_static;
                sfn->return_signed = fn->return_signed;
                sfn->shared_body = &fn->body;
                if (fn->return_msb_expr && fn->return_lsb_expr) {
                    uint64_t m = eval_const_expr_with_params(fn->return_msb_expr.get(), resolved);
                    uint64_t l = eval_const_expr_with_params(fn->return_lsb_expr.get(), resolved);
                    sfn->return_msb_expr = std::make_unique<NumberNode>(m, 32);
                    sfn->return_lsb_expr = std::make_unique<NumberNode>(l, 32);
                    sfn->return_width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                } else {
                    sfn->return_width = fn->return_width;
                }
                for (const auto& inp : fn->inputs) {
                    PortNode sinp(inp.name, inp.direction);
                    sinp.is_signed = inp.is_signed;
                    if (inp.default_value) sinp.default_value = inp.default_value->clone();
                    if (inp.msb_expr && inp.lsb_expr) {
                        uint64_t m = eval_const_expr_with_params(inp.msb_expr.get(), resolved);
                        uint64_t l = eval_const_expr_with_params(inp.lsb_expr.get(), resolved);
                        sinp.msb_expr = std::make_unique<NumberNode>(m, 32);
                        sinp.lsb_expr = std::make_unique<NumberNode>(l, 32);
                    }
                    sfn->inputs.push_back(std::move(sinp));
                }
                spec_cls->add_function(std::move(sfn));
            }

            for (const auto& t : base_cls->tasks) {
                auto st = std::make_unique<TaskNode>();
                st->name = t->name;
                st->is_automatic = t->is_automatic;
                st->is_virtual = t->is_virtual;
                st->is_static = t->is_static;
                st->shared_body = &t->body;
                for (const auto& port : t->ports) {
                    PortNode sport(port.name, port.direction);
                    sport.is_signed = port.is_signed;
                    if (port.default_value) sport.default_value = port.default_value->clone();
                    if (port.msb_expr && port.lsb_expr) {
                        uint64_t m = eval_const_expr_with_params(port.msb_expr.get(), resolved);
                        uint64_t l = eval_const_expr_with_params(port.lsb_expr.get(), resolved);
                        sport.msb_expr = std::make_unique<NumberNode>(m, 32);
                        sport.lsb_expr = std::make_unique<NumberNode>(l, 32);
                    }
                    st->ports.push_back(std::move(sport));
                }
                spec_cls->add_task(std::move(st));
            }

            for (const auto& c : base_cls->constraints) {
                std::vector<std::unique_ptr<ExpressionNode>> cexprs;
                for (const auto& e : c->exprs) if (e) cexprs.push_back(e->clone());
                spec_cls->add_constraint(std::make_unique<ConstraintBlockNode>(c->name, std::move(cexprs)));
            }

            std::shared_ptr<ClassNode> s_spec = std::move(spec_cls);
            class_map[canon_name] = s_spec;
            global_classes.push_back(s_spec);
            if (current_parsing_module) {
                current_parsing_module->classes.push_back(s_spec);
                current_parsing_module->class_map[canon_name] = s_spec.get();
            }
        }
        return canon_name;
    }

    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in class specialization");
    std::vector<std::pair<std::string, std::unique_ptr<ExpressionNode>>> named_args;
    std::vector<std::unique_ptr<ExpressionNode>> pos_args;

    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
        if (match(TokenType::TOKEN_DOT)) {
            std::string pname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier after '.'");
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after parameter name");
            auto pexpr = parse_expression();
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parameter value");
            named_args.push_back({pname, std::move(pexpr)});
        } else {
            bool is_type_arg = false;
            std::string type_arg_name = "";
            if (current.type == TokenType::TOKEN_VIRTUAL) {
                is_type_arg = true;
                type_arg_name = "virtual";
                advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    type_arg_name += " " + current.text;
                    advance();
                }
            } else if (current.type == TokenType::TOKEN_TYPE) {
                is_type_arg = true;
                advance();
                type_arg_name = current.text;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && is_interface_type(current.text)) {
                is_type_arg = true;
                type_arg_name = current.text;
                advance();
            }
            if (is_type_arg) {
                pos_args.push_back(std::make_unique<IdentifierNode>(type_arg_name));
            } else {
                pos_args.push_back(parse_expression());
            }
        }
        if (match(TokenType::TOKEN_COMMA)) continue;
        break;
    }
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing class specialization arguments");

    std::unordered_map<std::string, uint64_t> resolved;
    std::unordered_map<std::string, std::string> type_resolved;
    for (const auto& p : base_cls->parameters) {
        if (p.default_expr) resolved[p.name] = eval_const_expr(p.default_expr.get());
        else resolved[p.name] = 0;
    }
    for (size_t i = 0; i < pos_args.size() && i < base_cls->parameters.size(); ++i) {
        if (auto id = dynamic_cast<IdentifierNode*>(pos_args[i].get())) {
            if (id->name.rfind("virtual", 0) == 0 || is_type_identifier(id->name) || is_class(id->name) || is_interface_type(id->name)) {
                type_resolved[base_cls->parameters[i].name] = id->name;
                continue;
            }
        }
        try {
            resolved[base_cls->parameters[i].name] = eval_const_expr(pos_args[i].get());
        } catch (...) {
            if (auto id2 = dynamic_cast<IdentifierNode*>(pos_args[i].get())) {
                type_resolved[base_cls->parameters[i].name] = id2->name;
            }
        }
    }
    for (const auto& na : named_args) {
        resolved[na.first] = eval_const_expr(na.second.get());
    }

    std::string canon_name = base_name + "#(";
    for (size_t i = 0; i < base_cls->parameters.size(); ++i) {
        if (i > 0) canon_name += ",";
        std::string pname = base_cls->parameters[i].name;
        if (type_resolved.count(pname)) {
            canon_name += type_resolved[pname];
        } else {
            canon_name += std::to_string(resolved[pname]);
        }
    }
    canon_name += ")";

    if (class_map.find(canon_name) == class_map.end()) {
        auto spec_cls = std::make_unique<ClassNode>(canon_name, base_cls->base_class_name);
        spec_cls->template_class_name = base_name;
        spec_cls->param_values = resolved;
        spec_cls->is_parameterized = false;
        spec_cls->parameters = base_cls->parameters;

        for (const auto& mv : base_cls->member_vars) {
            ClassMemberVar smv;
            smv.name = mv.name;
            smv.is_signed = mv.is_signed;
            smv.is_rand = mv.is_rand;
            smv.is_randc = mv.is_randc;
            smv.is_static = mv.is_static;
            if (mv.default_expr) smv.default_expr = mv.default_expr->clone();
            if (mv.msb_expr && mv.lsb_expr) {
                uint64_t m = eval_const_expr_with_params(mv.msb_expr.get(), resolved);
                uint64_t l = eval_const_expr_with_params(mv.lsb_expr.get(), resolved);
                smv.msb_expr = std::make_unique<NumberNode>(m, 32);
                smv.lsb_expr = std::make_unique<NumberNode>(l, 32);
                smv.width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
            } else {
                smv.width = mv.width;
            }
            spec_cls->add_member_var(std::move(smv));
        }

        for (const auto& fn : base_cls->functions) {
            auto sfn = std::make_unique<FunctionNode>();
            sfn->name = fn->name;
            sfn->is_automatic = fn->is_automatic;
            sfn->is_virtual = fn->is_virtual;
            sfn->is_static = fn->is_static;
            sfn->return_signed = fn->return_signed;
            sfn->shared_body = &fn->body;
            if (fn->return_msb_expr && fn->return_lsb_expr) {
                uint64_t m = eval_const_expr_with_params(fn->return_msb_expr.get(), resolved);
                uint64_t l = eval_const_expr_with_params(fn->return_lsb_expr.get(), resolved);
                sfn->return_msb_expr = std::make_unique<NumberNode>(m, 32);
                sfn->return_lsb_expr = std::make_unique<NumberNode>(l, 32);
                sfn->return_width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
            } else {
                sfn->return_width = fn->return_width;
            }
            for (const auto& inp : fn->inputs) {
                PortNode sinp(inp.name, inp.direction);
                sinp.is_signed = inp.is_signed;
                if (inp.default_value) sinp.default_value = inp.default_value->clone();
                if (inp.msb_expr && inp.lsb_expr) {
                    uint64_t m = eval_const_expr_with_params(inp.msb_expr.get(), resolved);
                    uint64_t l = eval_const_expr_with_params(inp.lsb_expr.get(), resolved);
                    sinp.msb_expr = std::make_unique<NumberNode>(m, 32);
                    sinp.lsb_expr = std::make_unique<NumberNode>(l, 32);
                }
                sfn->inputs.push_back(std::move(sinp));
            }
            spec_cls->add_function(std::move(sfn));
        }

        for (const auto& t : base_cls->tasks) {
            auto st = std::make_unique<TaskNode>();
            st->name = t->name;
            st->is_automatic = t->is_automatic;
            st->is_virtual = t->is_virtual;
            st->is_static = t->is_static;
            st->shared_body = &t->body;
            for (const auto& port : t->ports) {
                PortNode sport(port.name, port.direction);
                sport.is_signed = port.is_signed;
                if (port.default_value) sport.default_value = port.default_value->clone();
                if (port.msb_expr && port.lsb_expr) {
                    uint64_t m = eval_const_expr_with_params(port.msb_expr.get(), resolved);
                    uint64_t l = eval_const_expr_with_params(port.lsb_expr.get(), resolved);
                    sport.msb_expr = std::make_unique<NumberNode>(m, 32);
                    sport.lsb_expr = std::make_unique<NumberNode>(l, 32);
                }
                st->ports.push_back(std::move(sport));
            }
            spec_cls->add_task(std::move(st));
        }

        for (const auto& c : base_cls->constraints) {
            std::vector<std::unique_ptr<ExpressionNode>> cexprs;
            for (const auto& e : c->exprs) if (e) cexprs.push_back(e->clone());
            spec_cls->add_constraint(std::make_unique<ConstraintBlockNode>(c->name, std::move(cexprs)));
        }

        std::shared_ptr<ClassNode> s_spec = std::move(spec_cls);
        class_map[canon_name] = s_spec;
        global_classes.push_back(s_spec);
        if (current_parsing_module) {
            current_parsing_module->classes.push_back(s_spec);
            current_parsing_module->class_map[canon_name] = s_spec.get();
        }
    }

    return canon_name;
}


std::unique_ptr<CovergroupNode> Parser::parse_covergroup() {
    expect(TokenType::TOKEN_COVERGROUP, "Expected 'covergroup'");
    std::string cg_name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected covergroup name");

    auto cg = std::make_unique<CovergroupNode>(cg_name);

    if (match(TokenType::TOKEN_LPAREN)) {
        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
            std::string dir = "input";
            if (current.type == TokenType::TOKEN_REF || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "ref")) {
                dir = "ref";
                advance();
            } else if (match(TokenType::TOKEN_INPUT)) {
                dir = "input";
            } else if (match(TokenType::TOKEN_OUTPUT)) {
                dir = "output";
            } else if (match(TokenType::TOKEN_INOUT)) {
                dir = "inout";
            }

            std::string type_str = "logic";
            bool is_signed = false;
            std::unique_ptr<ExpressionNode> msb = nullptr;
            std::unique_ptr<ExpressionNode> lsb = nullptr;

            if (match(TokenType::TOKEN_SIGNED)) is_signed = true;

            if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_WIRE ||
                current.type == TokenType::TOKEN_REG   || current.type == TokenType::TOKEN_BIT) {
                type_str = current.text;
                advance();
            } else if (current.type == TokenType::TOKEN_INTEGER) {
                type_str = "integer";
                is_signed = true;
                msb = std::make_unique<NumberNode>(31, 32);
                lsb = std::make_unique<NumberNode>(0, 32);
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint")) {
                type_str = current.text;
                is_signed = true;
                if (current.text == "byte") { msb = std::make_unique<NumberNode>(7, 32); }
                else if (current.text == "shortint") { msb = std::make_unique<NumberNode>(15, 32); }
                else if (current.text == "longint") { msb = std::make_unique<NumberNode>(63, 32); }
                else { msb = std::make_unique<NumberNode>(31, 32); }
                lsb = std::make_unique<NumberNode>(0, 32);
                advance();
            }

            if (match(TokenType::TOKEN_LBRACKET)) {
                msb = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in port range");
                lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
            }

            std::string port_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected argument name");

            PortNode pnode(port_name, dir, std::move(msb), std::move(lsb), is_signed, NetKind::VAR);
            pnode.type_name = type_str;

            if (match(TokenType::TOKEN_EQUAL)) {
                pnode.default_value = parse_expression();
            }

            cg->arguments.push_back(std::move(pnode));

            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing covergroup arguments");
    }

    if (match(TokenType::TOKEN_AT)) {
        expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
        cg->has_event_trigger = true;
        if (match(TokenType::TOKEN_POSEDGE)) cg->event_edge = EdgeType::POSEDGE;
        else if (match(TokenType::TOKEN_NEGEDGE)) cg->event_edge = EdgeType::NEGEDGE;
        else cg->event_edge = EdgeType::LEVEL;

        cg->event_signal = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected clock/event signal name");
        while (match(TokenType::TOKEN_DOT)) {
            cg->event_signal += "." + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.'");
        }
        if (current.type == TokenType::TOKEN_IFF || current.text == "iff") {
            advance();
            cg->iff_expr = parse_expression();
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing event trigger");
    }

    if (match(TokenType::TOKEN_WITH)) {
        if (current.type == TokenType::TOKEN_FUNCTION || current.text == "function") {
            advance();
        }
        if (current.text == "sample") {
            advance();
        }
        if (match(TokenType::TOKEN_LPAREN)) {
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                advance();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sample argument list");
        }
    }

    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after covergroup header");

    while (current.type != TokenType::TOKEN_ENDGROUP && current.type != TokenType::TOKEN_EOF) {
        std::string label = "";
        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            Token next_tok = peek_token();
            if (next_tok.type == TokenType::TOKEN_COLON) {
                label = current.text;
                advance();
                advance();
            } else if (current.text == "option") {
                advance();
                expect(TokenType::TOKEN_DOT, "Expected '.' after option");
                std::string opt_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected option identifier");
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in option assignment");
                auto val_expr = parse_expression();
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after option assignment");
                if (opt_name == "per_instance") {
                    cg->per_instance = true;
                }
                continue;
            }
        }

        if (current.type == TokenType::TOKEN_COVERPOINT) {
            advance();
            auto target_expr = parse_expression();
            auto cp = std::make_unique<CoverpointNode>(label, std::move(target_expr));

            if (match(TokenType::TOKEN_LBRACE)) {
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    if (match(TokenType::TOKEN_BINS)) {
                        std::string bin_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected bin name");
                        if (match(TokenType::TOKEN_LBRACKET)) {
                            while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) {
                                advance();
                            }
                            match(TokenType::TOKEN_RBRACKET);
                        }
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' after bin name");
                        expect(TokenType::TOKEN_LBRACE, "Expected '{' for bin values");
                        std::vector<InsideRange> bin_ranges;
                        while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                            if (match(TokenType::TOKEN_LBRACKET)) {
                                std::unique_ptr<ExpressionNode> low_expr;
                                if (current.text == "$") {
                                    advance();
                                    low_expr = std::make_unique<NumberNode>(0, 0, 64);
                                } else {
                                    low_expr = parse_expression();
                                }
                                expect(TokenType::TOKEN_COLON, "Expected ':' in bin range");
                                std::unique_ptr<ExpressionNode> high_expr;
                                if (current.text == "$") {
                                    advance();
                                    high_expr = std::make_unique<NumberNode>(~0ULL, 0, 64);
                                } else {
                                    high_expr = parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in bin range");
                                bin_ranges.push_back({std::move(low_expr), std::move(high_expr)});
                            } else {
                                auto val_expr = parse_expression();
                                bin_ranges.push_back({std::move(val_expr), nullptr});
                            }
                            match(TokenType::TOKEN_COMMA);
                        }
                        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing bin values");
                        if (match(TokenType::TOKEN_WITH)) {
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'with'");
                            int pdepth = 1;
                            while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                                if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                                else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                                advance();
                            }
                        }
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after bin declaration");
                        cp->bins.push_back(std::make_unique<CovergroupBinNode>(bin_name, std::move(bin_ranges)));
                    } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "option") {
                        advance();
                        expect(TokenType::TOKEN_DOT, "Expected '.' after option");
                        std::string opt_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected option identifier");
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in option assignment");
                        auto val_expr = parse_expression();
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after option assignment");
                        continue;
                    } else {
                        advance();
                    }
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing coverpoint body");
            } else {
                match(TokenType::TOKEN_SEMICOLON);
            }
            cg->add_coverpoint(std::move(cp));
        } else if (current.type == TokenType::TOKEN_CROSS) {
            advance();
            std::vector<std::string> cps;
            while (current.type == TokenType::TOKEN_IDENTIFIER) {
                cps.push_back(current.text);
                advance();
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            if (match(TokenType::TOKEN_LBRACE)) {
                int depth = 1;
                while (depth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LBRACE) depth++;
                    else if (current.type == TokenType::TOKEN_RBRACE) depth--;
                    advance();
                }
            }
            match(TokenType::TOKEN_SEMICOLON);
            cg->add_cross(std::make_unique<CoverCrossNode>(label, std::move(cps)));
        } else {
            advance();
        }
    }

    expect(TokenType::TOKEN_ENDGROUP, "Expected 'endgroup'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
    }
    return cg;
}


void Parser::bind_out_of_body_function(std::unique_ptr<FunctionNode> fn) {
    if (!fn) return;
    size_t colon_pos = fn->name.find("::");
    if (colon_pos == std::string::npos) return;

    std::string class_name = fn->name.substr(0, colon_pos);
    std::string method_name = fn->name.substr(colon_pos + 2);

    ClassNode* cls = find_class(class_name);
    if (!cls) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method implementation for undeclared class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    auto fit = cls->function_map.find(method_name);
    if (fit == cls->function_map.end()) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method '" + method_name + "' was not declared in class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    FunctionNode* proto = fit->second;
    if (!proto->is_extern) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method '" + method_name + "' in class '" + class_name + "' was not declared with 'extern' qualifier per IEEE 1800-2023 section 8.24");
    }

    if (proto->has_body) {
        throw std::runtime_error("[CAS-DTINPCIL] Duplicate implementation of extern method '" + method_name + "' in class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    if (fn->inputs.size() != proto->inputs.size()) {
        throw std::runtime_error("[CAS-DTINPCIL] Argument count mismatch in out-of-body implementation of method '" + method_name + "' in class '" + class_name + "' (expected " + std::to_string(proto->inputs.size()) + ", got " + std::to_string(fn->inputs.size()) + ") per IEEE 1800-2023 section 8.24");
    }

    if (method_name != "new" && fn->return_width != 0 && proto->return_width != 0) {
        if (fn->return_width != proto->return_width || fn->return_signed != proto->return_signed) {
            throw std::runtime_error("[CAS-DTINPCIL] Return type mismatch in out-of-body implementation of method '" + method_name + "' in class '" + class_name + "' per IEEE 1800-2023 section 8.24");
        }
    }

    proto->body = std::move(fn->body);
    proto->has_body = true;
    if (!fn->inputs.empty()) {
        proto->inputs = std::move(fn->inputs);
    }
}

void Parser::bind_out_of_body_task(std::unique_ptr<TaskNode> t) {
    if (!t) return;
    size_t colon_pos = t->name.find("::");
    if (colon_pos == std::string::npos) return;

    std::string class_name = t->name.substr(0, colon_pos);
    std::string method_name = t->name.substr(colon_pos + 2);

    ClassNode* cls = find_class(class_name);
    if (!cls) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task implementation for undeclared class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    auto tit = cls->task_map.find(method_name);
    if (tit == cls->task_map.end()) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task '" + method_name + "' was not declared in class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    TaskNode* proto = tit->second;
    if (!proto->is_extern) {
        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task '" + method_name + "' in class '" + class_name + "' was not declared with 'extern' qualifier per IEEE 1800-2023 section 8.24");
    }

    if (proto->has_body) {
        throw std::runtime_error("[CAS-DTINPCIL] Duplicate implementation of extern task '" + method_name + "' in class '" + class_name + "' per IEEE 1800-2023 section 8.24");
    }

    if (t->ports.size() != proto->ports.size()) {
        throw std::runtime_error("[CAS-DTINPCIL] Argument count mismatch in out-of-body implementation of task '" + method_name + "' in class '" + class_name + "' (expected " + std::to_string(proto->ports.size()) + ", got " + std::to_string(t->ports.size()) + ") per IEEE 1800-2023 section 8.24");
    }

    proto->body = std::move(t->body);
    proto->has_body = true;
    if (!t->ports.empty()) {
        proto->ports = std::move(t->ports);
    }
}

