#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::unique_ptr<ModuleNode> Parser::parse_module_header_and_ports(bool is_iface, bool is_prog) {
        auto mod = is_iface ? std::make_unique<InterfaceNode>() : 
                   (is_prog ? std::make_unique<ProgramNode>() : std::make_unique<ModuleNode>());
        current_parsing_module = mod.get();
        if (Lexer::global_timescale_encountered) {
            mod->has_timescale_directive = true;
            mod->default_timescale_unit = Lexer::global_time_unit_str;
            mod->default_timescale_prec = Lexer::global_time_precision_str;
        } else if (!global_timeunit_val.empty()) {
            mod->has_compilation_unit_timeunit = true;
            mod->default_timescale_unit = global_timeunit_val;
            mod->default_timescale_prec = !global_timeprec_val.empty() ? global_timeprec_val : Lexer::global_time_precision_str;
        } else {
            mod->default_timescale_unit = !global_timeunit_val.empty() ? global_timeunit_val : Lexer::global_time_unit_str;
            mod->default_timescale_prec = !global_timeprec_val.empty() ? global_timeprec_val : Lexer::global_time_precision_str;
        }
        for (const auto& w : global_wildcard_imports) {
            mod->wildcard_imports.push_back(w);
        }
        for (const auto& kv : global_explicit_imports) {
            mod->explicit_imports[kv.first] = kv.second;
        }
        if (current.type == TokenType::TOKEN_AUTOMATIC) {
            mod->is_automatic = true;
            advance();
        } else if (current.type == TokenType::TOKEN_STATIC) {
            mod->is_automatic = false;
            advance();
        }
        mod->defined_in_file = current.filename;
        mod->defined_on_line = current.line;
        mod->default_nettype = Lexer::get_default_nettype();
        mod->compilation_unit_id = current_compilation_unit_id;
        mod->name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, is_iface ? "Expected interface name" : (is_prog ? "Expected program name" : "Expected module name"));
        if (is_iface) known_interfaces.insert(mod->name);

        while (current.type == TokenType::TOKEN_IMPORT) {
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

        for (const auto& gp : global_parameters) {
            mod->parameters.push_back(gp);
        }
        // Compilation unit variables belong to $unit, do not clone into modules
        // for (const auto& gs : global_signals) {
        //     mod->signals.push_back(gs.clone());
        // }
        for (const auto& ge : global_events) {
            mod->events.push_back(ge);
        }

        for (const auto& gt : global_typedefs) {
            if (gt->enum_type) mod->typedefs.push_back(std::make_unique<TypedefNode>(gt->type_name, gt->enum_type));
            else if (gt->struct_type) mod->typedefs.push_back(std::make_unique<TypedefNode>(gt->type_name, gt->struct_type));
        }

        for (const auto& gc : global_classes) {
            mod->classes.push_back(gc);
            mod->class_map[gc->name] = gc.get();
        }

        for (const auto& gdpi : global_dpi_imports) {
            mod->dpi_imports.push_back(gdpi);
            mod->dpi_import_map[gdpi->sv_name] = gdpi.get();
        }

        for (const auto& gexp : global_dpi_exports) {
            mod->dpi_exports.push_back(gexp);
            mod->dpi_export_map[gexp->c_name] = gexp.get();
            mod->dpi_export_map[gexp->sv_name] = gexp.get();
        }

        if (match(TokenType::TOKEN_HASH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in module header");
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                bool is_local = (current.type == TokenType::TOKEN_LOCALPARAM);
                if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
                    advance();
                }
                bool is_type_param = false;
                if (current.type == TokenType::TOKEN_TYPE || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "type")) {
                    is_type_param = true;
                    advance();
                }
                if (is_type_param) {
                    while (true) {
                        std::string pname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                        std::unique_ptr<ExpressionNode> def_expr = nullptr;
                        if (match(TokenType::TOKEN_EQUAL)) {
                            if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
                                auto st = parse_struct_or_union_body();
                                struct_typedef_map[pname] = st;
                                if (mod) {
                                    mod->struct_typedefs[pname] = st;
                                    if (st->is_packed && st->total_width > 0) {
                                        VariableDimMetadata svdm;
                                        svdm.name = pname;
                                        svdm.dimensions.push_back(ArrayDimInfo{(int64_t)st->total_width - 1, 0, false});
                                        svdm.is_vector_or_array = true;
                                        mod->type_dimensions[pname] = svdm;
                                        global_type_dimensions[pname] = svdm;
                                    }
                                }
                                def_expr = std::make_unique<IdentifierNode>(pname);
                            } else if (current.type == TokenType::TOKEN_TYPE) {
                                def_expr = parse_expression();
                            } else {
                                std::string def_type = "";
                                int paren_depth = 0;
                                int bracket_depth = 0;
                                int brace_depth = 0;
                                while (current.type != TokenType::TOKEN_EOF) {
                                    if (paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
                                        if (current.type == TokenType::TOKEN_COMMA || current.type == TokenType::TOKEN_RPAREN || current.type == TokenType::TOKEN_SEMICOLON) {
                                            break;
                                        }
                                    }
                                    if (current.type == TokenType::TOKEN_LPAREN) paren_depth++;
                                    else if (current.type == TokenType::TOKEN_RPAREN) paren_depth--;
                                    else if (current.type == TokenType::TOKEN_LBRACKET) bracket_depth++;
                                    else if (current.type == TokenType::TOKEN_RBRACKET) bracket_depth--;
                                    else if (current.type == TokenType::TOKEN_LBRACE) brace_depth++;
                                    else if (current.type == TokenType::TOKEN_RBRACE) brace_depth--;

                                    if (!def_type.empty() && def_type.back() != ':' && def_type.back() != '#' && def_type.back() != '[' && def_type.back() != '(' && current.text != "::" && current.text != "[" && current.text != "]" && current.text != ")" && current.text != ",") {
                                        def_type += " ";
                                    }
                                    def_type += current.text;
                                    advance();
                                }
                                def_expr = std::make_unique<IdentifierNode>(def_type);
                            }
                        }
                        mod->parameters.push_back(ParameterDef(pname, std::move(def_expr), is_local, "type"));
                        if (match(TokenType::TOKEN_COMMA)) {
                            if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM ||
                                current.type == TokenType::TOKEN_TYPE || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "type")) {
                                break;
                            }
                            if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || 
                                current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_INTEGER ||
                                current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_SIGNED ||
                                current.type == TokenType::TOKEN_UNSIGNED ||
                                (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "string" || current.text == "real" || current.text == "chandle"))) {
                                break;
                            }
                            continue;
                        }
                        break;
                    }
                    continue;
                }
                bool has_type = false;
                std::string ptype = "";
                bool is_signed = false;
                std::unique_ptr<ExpressionNode> p_msb;
                std::unique_ptr<ExpressionNode> p_lsb;
                bool has_range = false;
                while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || 
                       current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_INTEGER ||
                       current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED || 
                       current.type == TokenType::TOKEN_BIT ||
                       (!has_type && is_type_identifier(current.text)) ||
                       (!has_type && current.type == TokenType::TOKEN_IDENTIFIER && (peek_token().type == TokenType::TOKEN_COLON_COLON || peek_token().type == TokenType::TOKEN_IDENTIFIER))) {
                    has_type = true;
                    if (current.type == TokenType::TOKEN_SIGNED) is_signed = true;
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
                        p_msb = parse_expression();
                        if (match(TokenType::TOKEN_COLON)) {
                            p_lsb = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                        has_range = true;
                    }
                }
                while (match(TokenType::TOKEN_LBRACKET)) {
                    p_msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        p_lsb = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                    has_range = true;
                }
                std::string pname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                std::vector<AstDimension> param_unpacked_dims;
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
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    param_unpacked_dims.push_back(std::move(ad));
                }
                std::unique_ptr<ExpressionNode> pexpr = nullptr;
                if (match(TokenType::TOKEN_EQUAL)) {
                    pexpr = parse_expression();
                } else {
                    pexpr = std::make_unique<NumberNode>(0ULL, 32, false, true);
                }
                ParameterDef pdef(pname, std::move(pexpr), is_local, ptype);
                if (!param_unpacked_dims.empty()) {
                    pdef.is_array = true;
                    pdef.unpacked_dimensions = std::move(param_unpacked_dims);
                }
                if (has_range && p_msb) {
                    pdef.has_range = true;
                    pdef.msb_expr = p_msb->clone();
                    if (p_lsb) pdef.lsb_expr = p_lsb->clone();
                }
                pdef.is_signed = is_signed;
                mod->parameters.push_back(std::move(pdef));

                if (match(TokenType::TOKEN_COMMA)) continue;
                else break;
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parameter list");
        }

        // Parse Ports in module header
        if (match(TokenType::TOKEN_LPAREN)) {
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                std::string dir = "";
                if (current.type == TokenType::TOKEN_INPUT) { dir = "input"; advance(); }
                else if (current.type == TokenType::TOKEN_OUTPUT) { dir = "output"; advance(); }
                else if (current.type == TokenType::TOKEN_INOUT) { dir = "inout"; advance(); }
                else if (current.type == TokenType::TOKEN_REF || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "ref")) { dir = "ref"; advance(); }
                bool is_var_port = false;
                if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") {
                    is_var_port = true;
                    advance();
                }
                else if (current.type == TokenType::TOKEN_INTERFACE) {
                    advance();
                    std::string mp_name = "";
                    if (match(TokenType::TOKEN_DOT)) {
                        mp_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected modport identifier after '.'");
                    }
                    std::string pname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected interface port identifier");
                    PortNode port(pname, "interface");
                    port.is_interface = true;
                    port.modport_name = mp_name;
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        port.is_array = true;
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
                        port.unpacked_dimensions.push_back(std::move(ad));
                    }
                    if (!port.unpacked_dimensions.empty()) {
                        port.bound1_expr = port.unpacked_dimensions[0].left_expr->clone();
                        if (port.unpacked_dimensions[0].right_expr) {
                            port.bound2_expr = port.unpacked_dimensions[0].right_expr->clone();
                        }
                    }
                    mod->ports.push_back(std::move(port));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                if (dir.empty() && current.type == TokenType::TOKEN_IDENTIFIER) {
                    Token next_tok = peek_token();
                    if (next_tok.type == TokenType::TOKEN_DOT) {
                        std::string iface_type = current.text;
                        advance();
                        expect(TokenType::TOKEN_DOT, "Expected '.' in modport port typing");
                        std::string mp_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected modport name");
                        std::string pname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected port identifier");
                        PortNode port(pname, "interface");
                        port.is_interface = true;
                        port.interface_type_name = iface_type;
                        port.modport_name = mp_name;
                        port.type_name = iface_type + "." + mp_name;
                        while (match(TokenType::TOKEN_LBRACKET)) {
                            port.is_array = true;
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
                            port.unpacked_dimensions.push_back(std::move(ad));
                        }
                        if (!port.unpacked_dimensions.empty()) {
                            port.bound1_expr = port.unpacked_dimensions[0].left_expr->clone();
                            if (port.unpacked_dimensions[0].right_expr) {
                                port.bound2_expr = port.unpacked_dimensions[0].right_expr->clone();
                            }
                        }
                        mod->ports.push_back(std::move(port));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    if (next_tok.type == TokenType::TOKEN_IDENTIFIER) {
                        std::string iface_type = current.text;
                        advance();
                        std::string pname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected port identifier");
                        PortNode port(pname, "interface");
                        port.is_interface = true;
                        port.interface_type_name = iface_type;
                        port.type_name = iface_type;
                        while (match(TokenType::TOKEN_LBRACKET)) {
                            port.is_array = true;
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
                            port.unpacked_dimensions.push_back(std::move(ad));
                        }
                        if (!port.unpacked_dimensions.empty()) {
                            port.bound1_expr = port.unpacked_dimensions[0].left_expr->clone();
                            if (port.unpacked_dimensions[0].right_expr) {
                                port.bound2_expr = port.unpacked_dimensions[0].right_expr->clone();
                            }
                        }
                        mod->ports.push_back(std::move(port));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                }

                bool is_signed_port = false;
                bool is_int_port = false;
                std::string int_port_type = "";
                bool is_real_port = false;
                bool is_shortreal_port = false;
                if (current.type == TokenType::TOKEN_SIGNED) {
                    is_signed_port = true;
                    advance();
                }
                std::string port_user_type = "";
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    Token next_tok = peek_token();
                    if (next_tok.type == TokenType::TOKEN_COLON_COLON) {
                        std::string pkg = current.text;
                        advance();
                        advance();
                        port_user_type = pkg + "::" + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected type identifier after '::'");
                    } else if (next_tok.type == TokenType::TOKEN_IDENTIFIER ||
                               (next_tok.type == TokenType::TOKEN_LBRACKET && is_type_identifier(current.text))) {
                        if (current.text != "input" && current.text != "output" && current.text != "inout" && current.text != "ref" && current.text != "var" &&
                            current.text != "int" && current.text != "byte" && current.text != "shortint" && current.text != "longint") {
                            port_user_type = current.text;
                            auto enum_info = get_enum_typedef(current.text);
                            if (enum_info && enum_info->is_signed) is_signed_port = true;
                            advance();
                        }
                    }
                }
                bool is_chandle_port = (current.type == TokenType::TOKEN_CHANDLE || 
                                       (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "chandle") ||
                                       port_user_type == "chandle");
                bool is_semaphore_port = (current.type == TokenType::TOKEN_SEMAPHORE || 
                                         (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "semaphore") ||
                                         port_user_type == "semaphore");
                bool is_mailbox_port = (current.type == TokenType::TOKEN_MAILBOX || 
                                       (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "mailbox") ||
                                       port_user_type == "mailbox");
                bool is_string_port = (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "string") ||
                                      port_user_type == "string";
                NetKind port_kind = (dir == "ref" || is_var_port) ? NetKind::VAR : NetKind::WIRE;
                if (!port_user_type.empty()) {
                    if (is_class(port_user_type) || is_chandle_port || is_semaphore_port || is_mailbox_port || is_string_port) {
                        port_kind = NetKind::VAR;
                    }
                }
                if (is_chandle_port || is_semaphore_port || is_mailbox_port || is_string_port) {
                    port_kind = NetKind::VAR;
                    if (current.type == TokenType::TOKEN_CHANDLE || current.type == TokenType::TOKEN_SEMAPHORE ||
                        current.type == TokenType::TOKEN_MAILBOX ||
                        (current.type == TokenType::TOKEN_IDENTIFIER &&
                         (current.text == "chandle" || current.text == "semaphore" || current.text == "mailbox" || current.text == "string"))) {
                        advance();
                    }
                    if (is_mailbox_port && match(TokenType::TOKEN_HASH)) {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' in mailbox parameter");
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing mailbox parameter");
                    }
                }
                if (current.type == TokenType::TOKEN_REAL || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "real" || current.text == "realtime"))) {
                    is_real_port = true;
                    port_user_type = "real";
                    port_kind = NetKind::VAR;
                    advance();
                } else if (current.type == TokenType::TOKEN_SHORTREAL || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortreal")) {
                    is_shortreal_port = true;
                    port_user_type = "shortreal";
                    port_kind = NetKind::VAR;
                    advance();
                } else if (current.type == TokenType::TOKEN_IDENTIFIER &&
                    (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint")) {
                    is_int_port = true;
                    int_port_type = current.text;
                    is_signed_port = true;
                    port_kind = NetKind::VAR;
                    advance();
                } else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || 
                    current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_BIT) {
                    port_kind = NetKind::VAR;
                    if (current.type == TokenType::TOKEN_INTEGER) is_signed_port = true;
                    if (current.type == TokenType::TOKEN_BIT) port_user_type = "bit";
                    advance();
                } else if (current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_WAND ||
                           current.type == TokenType::TOKEN_WOR || current.type == TokenType::TOKEN_TRI ||
                           (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "uwire" || current.text == "trireg" || current.text == "tri0" || current.text == "tri1"))) {
                    port_kind = (current.type == TokenType::TOKEN_WAND) ? NetKind::WAND :
                                ((current.type == TokenType::TOKEN_WOR) ? NetKind::WOR :
                                 ((current.type == TokenType::TOKEN_TRI) ? NetKind::TRI : NetKind::WIRE));
                    advance();
                    if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
                        is_signed_port = true; advance();
                    } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
                        is_signed_port = false; advance();
                    }
                    if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
                        current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_REAL ||
                        current.type == TokenType::TOKEN_SHORTREAL || current.type == TokenType::TOKEN_INTEGER ||
                        (current.type == TokenType::TOKEN_IDENTIFIER &&
                         (current.text == "int" || current.text == "byte" || current.text == "shortint" ||
                          current.text == "longint" || is_type_identifier(current.text)))) {
                        if (current.type == TokenType::TOKEN_INTEGER) is_signed_port = true;
                        if (current.type == TokenType::TOKEN_REAL || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "real" || current.text == "realtime"))) {
                            is_real_port = true;
                            port_user_type = "real";
                        } else if (current.type == TokenType::TOKEN_SHORTREAL || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortreal")) {
                            is_shortreal_port = true;
                            port_user_type = "shortreal";
                        } else if (current.type == TokenType::TOKEN_BIT) {
                            port_user_type = "bit";
                        } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
                            if (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint") {
                                is_int_port = true;
                                int_port_type = current.text;
                                is_signed_port = true;
                            } else {
                                port_user_type = current.text;
                                auto enum_info = get_enum_typedef(current.text);
                                if (enum_info && enum_info->is_signed) is_signed_port = true;
                            }
                        }
                        advance();
                    }
                }
                if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
                    is_signed_port = true;
                    advance();
                } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
                    is_signed_port = false;
                    advance();
                }

                std::vector<AstDimension> packed_dims;
                std::unique_ptr<ExpressionNode> msb = nullptr;
                std::unique_ptr<ExpressionNode> lsb = nullptr;
                while (match(TokenType::TOKEN_LBRACKET)) {
                    auto m = parse_expression();
                    expect(TokenType::TOKEN_COLON, "Expected ':' in port range");
                    auto l = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
                    AstDimension ad;
                    ad.left_expr = m->clone();
                    ad.right_expr = l->clone();
                    ad.is_single = false;
                    packed_dims.push_back(std::move(ad));
                    if (!msb) {
                        msb = std::move(m);
                        lsb = std::move(l);
                    }
                }
                if (packed_dims.size() > 1) {
                    uint32_t total_w = 1;
                    bool all_const = true;
                    for (const auto& pd : packed_dims) {
                        int64_t v1 = 0, v2 = 0;
                        if (auto nl = dynamic_cast<NumberNode*>(pd.left_expr.get())) v1 = (int64_t)nl->aval;
                        else all_const = false;
                        if (auto nr = dynamic_cast<NumberNode*>(pd.right_expr.get())) v2 = (int64_t)nr->aval;
                        else all_const = false;
                        if (all_const) {
                            uint32_t d_w = (v1 >= v2) ? (uint32_t)(v1 - v2 + 1) : (uint32_t)(v2 - v1 + 1);
                            total_w *= d_w;
                        }
                    }
                    if (all_const && total_w > 0) {
                        msb = std::make_unique<NumberNode>((uint64_t)(total_w - 1), 32);
                        lsb = std::make_unique<NumberNode>(0ULL, 32);
                    }
                } else if (packed_dims.empty()) {
                    if (is_chandle_port || is_semaphore_port || is_mailbox_port || is_string_port || is_real_port) {
                        msb = std::make_unique<NumberNode>(63, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    } else if (is_shortreal_port) {
                        msb = std::make_unique<NumberNode>(31, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    } else if (is_int_port) {
                        uint32_t iw = 32;
                        if (int_port_type == "byte") iw = 8;
                        else if (int_port_type == "shortint") iw = 16;
                        else if (int_port_type == "longint") iw = 64;
                        msb = std::make_unique<NumberNode>(iw - 1, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    }
                }

                while (true) {
                    std::string pname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected port identifier");
                    PortNode port(pname, dir, msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_port, port_kind);
                    port.packed_dimensions = packed_dims;
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        port.is_array = true;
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
                        port.unpacked_dimensions.push_back(std::move(ad));
                    }
                    if (!port.unpacked_dimensions.empty()) {
                        port.bound1_expr = port.unpacked_dimensions[0].left_expr->clone();
                        if (port.unpacked_dimensions[0].right_expr) {
                            port.bound2_expr = port.unpacked_dimensions[0].right_expr->clone();
                        }
                    }
                    if (is_int_port) {
                        port.type_name = int_port_type;
                    }
                    if (is_chandle_port) {
                        port.is_chandle = true;
                        port.type_name = "chandle";
                    }
                    if (is_semaphore_port) {
                        port.is_semaphore = true;
                        port.type_name = "semaphore";
                    }
                    if (is_mailbox_port) {
                        port.is_mailbox = true;
                        port.type_name = "mailbox";
                    }
                    if (is_string_port) {
                        port.type_name = "string";
                    }
                    if (is_real_port) {
                        port.type_name = "real";
                    }
                    if (is_shortreal_port) {
                        port.type_name = "shortreal";
                    }
                    if (port_user_type == "bit") {
                        port.is_2state = true;
                        port.type_name = "bit";
                    }
                    if (port.type_name.empty() && !port_user_type.empty()) {
                        port.type_name = port_user_type;
                    }
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        port.default_value = parse_expression();
                    }
                    mod->ports.push_back(std::move(port));

                    if (match(TokenType::TOKEN_COMMA)) {
                        if (current.type == TokenType::TOKEN_RPAREN) {
                            break;
                        }
                        if (current.type == TokenType::TOKEN_INPUT || current.type == TokenType::TOKEN_OUTPUT || current.type == TokenType::TOKEN_INOUT ||
                            (current.type == TokenType::TOKEN_REF || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "ref" || current.text == "var"))) ||
                            current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_WIRE || 
                            current.type == TokenType::TOKEN_WAND || current.type == TokenType::TOKEN_WOR || current.type == TokenType::TOKEN_TRI ||
                            current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_SIGNED ||
                            current.type == TokenType::TOKEN_UNSIGNED || current.type == TokenType::TOKEN_BIT ||
                            current.type == TokenType::TOKEN_INTERFACE ||
                            (current.type == TokenType::TOKEN_IDENTIFIER && (peek_token().type == TokenType::TOKEN_IDENTIFIER || peek_token().type == TokenType::TOKEN_DOT || peek_token().type == TokenType::TOKEN_SIGNED || peek_token().type == TokenType::TOKEN_UNSIGNED))) {
                            break;
                        }
                        continue;
                    }

                    if (current.type != TokenType::TOKEN_RPAREN) {
                        std::string loc = current.filename.empty() 
                            ? ("line " + std::to_string(current.line)) 
                            : (current.filename + ":" + std::to_string(current.line));
                        throw std::runtime_error(loc + ": error: Expected ',' or ')' in module port list (found: '" + current.text + "')");
                    }
                    break;
                }
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing port list");
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after module header");
    return mod;
}

bool Parser::parse_module_modport_or_clocking(ModuleNode* mod, bool is_iface, bool is_prog) {
            if (current.type == TokenType::TOKEN_MODPORT || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "modport")) {
                advance();
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                    std::string mp_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected modport identifier");
                    auto mp_node = std::make_unique<ModportItemNode>(mp_name);
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in modport");
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        std::string pdir = "";
                        if (current.type == TokenType::TOKEN_INPUT) { pdir = "input"; advance(); }
                        else if (current.type == TokenType::TOKEN_OUTPUT) { pdir = "output"; advance(); }
                        else if (current.type == TokenType::TOKEN_INOUT) { pdir = "inout"; advance(); }
                        else if (current.type == TokenType::TOKEN_REF || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "ref")) { pdir = "ref"; advance(); }
                        else if (current.type == TokenType::TOKEN_IMPORT || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "import")) { pdir = "import"; advance(); }
                        else if (current.type == TokenType::TOKEN_EXPORT || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "export")) { pdir = "export"; advance(); }
                        else if (current.type == TokenType::TOKEN_CLOCKING || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "clocking")) { pdir = "clocking"; advance(); }
                        else {
                            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                                ": error: Expected 'input', 'output', 'inout', 'ref', 'import', or 'export' in modport port list (found: '" + current.text + "')");
                        }
                        while (true) {
                            if (current.type == TokenType::TOKEN_FUNCTION || current.type == TokenType::TOKEN_TASK) advance();
                            std::string sig_name = "";
                            std::string int_name = "";
                            if (match(TokenType::TOKEN_DOT)) {
                                sig_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected port identifier after '.' in modport");
                                expect(TokenType::TOKEN_LPAREN, "Expected '(' after modport port identifier");
                                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                                    int_name = current.text;
                                    advance();
                                    while (match(TokenType::TOKEN_DOT)) {
                                        int_name += "." + current.text;
                                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in modport expression");
                                    }
                                } else {
                                    auto expr = parse_expression();
                                    if (auto id = dynamic_cast<IdentifierNode*>(expr.get())) int_name = id->name;
                                }
                                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing modport port expression");
                            } else {
                                sig_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected signal or method name in modport");
                                if (match(TokenType::TOKEN_LPAREN)) {
                                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing method prototype in modport");
                                }
                            }
                            mp_node->add_port(pdir, sig_name, int_name);
                            if (match(TokenType::TOKEN_COMMA)) {
                                if (current.type == TokenType::TOKEN_INPUT || 
                                    current.type == TokenType::TOKEN_OUTPUT || 
                                    current.type == TokenType::TOKEN_INOUT ||
                                    current.type == TokenType::TOKEN_REF ||
                                    current.type == TokenType::TOKEN_IMPORT ||
                                    current.type == TokenType::TOKEN_EXPORT ||
                                    current.type == TokenType::TOKEN_CLOCKING ||
                                    current.text == "ref" || current.text == "import" || current.text == "export" || current.text == "clocking" ||
                                    current.type == TokenType::TOKEN_RPAREN) {
                                    break;
                                }
                                continue;
                            }
                            break;
                        }
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing modport");
                    mod->modport_map[mp_name] = mp_node.get();
                    mod->modports.push_back(std::move(mp_node));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after modport declaration");
                return true;
            }

            if (current.type == TokenType::TOKEN_DEFAULT && (peek_token().type == TokenType::TOKEN_DISABLE || (peek_token().type == TokenType::TOKEN_IDENTIFIER && peek_token().text == "disable"))) {
                advance(); // consume 'default'
                advance(); // consume 'disable'
                if (match(TokenType::TOKEN_IFF) || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff")) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                }
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'default disable iff'");
                auto dis_expr = parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing 'default disable iff'");
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after 'default disable iff'");
                mod->default_disable_iff = std::move(dis_expr);
                return true;
            }

            bool is_def_cb = false;
            bool is_global_cb = false;
            if ((current.type == TokenType::TOKEN_DEFAULT || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "default" || current.text == "global"))) &&
                (peek_token().type == TokenType::TOKEN_CLOCKING || (peek_token().type == TokenType::TOKEN_IDENTIFIER && peek_token().text == "clocking"))) {
                if (current.text == "global") is_global_cb = true;
                advance(); // consume 'default' or 'global'
                advance(); // consume 'clocking'
                if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_SEMICOLON) {
                    std::string cb_name = current.text;
                    advance(); // consume cb_name
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after default clocking");
                    mod->default_clocking_name = cb_name;
                    mod->default_clocking_nodes.push_back(std::make_unique<DefaultClockingNode>(cb_name));
                    return true;
                }
                is_def_cb = true;
            }
            if (current.type == TokenType::TOKEN_CLOCKING || is_def_cb || is_global_cb) {
                if (!is_def_cb && !is_global_cb) advance();
                std::string cb_name = "";
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    cb_name = current.text;
                    advance();
                } else if (is_def_cb || is_global_cb) {
                    cb_name = is_global_cb ? "__global_cb" : "__default_cb";
                } else {
                    throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                        ": error: Expected clocking identifier");
                }
                expect(TokenType::TOKEN_AT, "Expected '@' in clocking block event control");
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '@'");
                EdgeType edge = EdgeType::LEVEL;
                if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
                else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;
                std::string clk_sig = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected clock signal identifier");
                while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_COLON_COLON) {
                    std::string sep = (current.type == TokenType::TOKEN_COLON_COLON) ? "::" : ".";
                    advance();
                    clk_sig += sep + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in clocking signal");
                }
                if (current.type == TokenType::TOKEN_IFF || current.text == "iff") {
                    advance();
                    parse_expression();
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing clocking event");
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after clocking header");

                auto cb_node = std::make_unique<ClockingBlockNode>(cb_name, is_def_cb);
                cb_node->clock_edge = edge;
                cb_node->clock_signal = clk_sig;

                while (current.type != TokenType::TOKEN_ENDCLOCKING && current.type != TokenType::TOKEN_EOF) {
                    if (match(TokenType::TOKEN_DEFAULT)) {
                        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                            if (match(TokenType::TOKEN_INPUT)) {
                                cb_node->default_input_skew = parse_skew_spec();
                                if (cb_node->default_input_skew == "1step") {
                                    cb_node->default_input_skew_type = SkewType::STEP;
                                } else {
                                    cb_node->default_input_skew_type = SkewType::TIME;
                                }
                            } else if (match(TokenType::TOKEN_OUTPUT)) {
                                cb_node->default_output_skew = parse_skew_spec();
                                cb_node->default_output_skew_type = SkewType::TIME;
                                try {
                                    cb_node->default_output_skew_val = std::stoull(cb_node->default_output_skew);
                                } catch (...) {}
                            } else {
                                advance();
                            }
                        }
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after default clocking skew");
                        continue;
                    }

                    if (current.type == TokenType::TOKEN_INPUT || 
                        current.type == TokenType::TOKEN_OUTPUT || 
                        current.type == TokenType::TOKEN_INOUT) {
                        std::string pdir = current.text;
                        advance();
                        std::string skew = parse_skew_spec();
                        while (true) {
                            std::string sig = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected signal name in clocking item");
                            cb_node->add_item(pdir, sig, skew);
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after clocking signal list");
                        continue;
                    }

                    advance();
                }
                expect(TokenType::TOKEN_ENDCLOCKING, "Expected 'endclocking'");
                if (match(TokenType::TOKEN_COLON)) {
                    match(TokenType::TOKEN_IDENTIFIER);
                }
                if (is_def_cb || mod->default_clocking_name.empty()) {
                    if (is_def_cb) mod->default_clocking_name = cb_name;
                }
                mod->clocking_block_map[cb_name] = cb_node.get();
                mod->clocking_blocks.push_back(std::move(cb_node));
                return true;
            }
    return false;
}
