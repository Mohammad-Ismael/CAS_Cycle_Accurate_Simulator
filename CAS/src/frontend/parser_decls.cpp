#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

bool Parser::parse_module_decl_item(ModuleNode* mod, bool is_iface, bool is_prog) {
            if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
                bool is_local = (current.type == TokenType::TOKEN_LOCALPARAM);
                advance();
                bool is_type_param = false;
                if (current.type == TokenType::TOKEN_TYPE || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "type")) {
                    is_type_param = true;
                    advance();
                }
                if (is_type_param) {
                    while (true) {
                        std::string pname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier");
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in type parameter assignment");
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
                            mod->parameters.push_back(ParameterDef(pname, std::make_unique<IdentifierNode>(pname), is_local, "type"));
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        std::string def_type = current.text;
                        advance();
                        while (current.type == TokenType::TOKEN_LBRACKET || current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_COLON_COLON || current.type == TokenType::TOKEN_HASH) {
                            if (match(TokenType::TOKEN_LBRACKET)) {
                                def_type += "[";
                                auto idx = parse_expression();
                                if (match(TokenType::TOKEN_COLON)) {
                                    parse_expression();
                                }
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in type parameter indexing");
                                def_type += "]";
                            } else if (match(TokenType::TOKEN_HASH)) {
                                def_type += "#(";
                                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in type parameter specialization");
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
                                    def_type += current.text;
                                    advance();
                                }
                                def_type += ")";
                            } else if (match(TokenType::TOKEN_DOT) || match(TokenType::TOKEN_COLON_COLON)) {
                                def_type += "." + current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' or '::' in type parameter");
                            }
                        }
                        uint32_t tw = 1;
                        bool sgn = false;
                        auto st = get_struct_typedef(def_type);
                        if (!st) {
                            auto dot_p = def_type.rfind('.');
                            if (dot_p != std::string::npos) st = get_struct_typedef(def_type.substr(dot_p + 1));
                        }
                        if (st) {
                            tw = st->total_width;
                            sgn = st->is_signed;
                            mod->struct_typedefs[pname] = st;
                            struct_typedef_map[pname] = st;
                        }
                        mod->simple_typedefs[pname] = {pname, def_type, tw, sgn};
                        mod->parameters.push_back(ParameterDef(pname, std::make_unique<IdentifierNode>(def_type), is_local, "type"));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after type parameter declaration");
                    return true;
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
                while (true) {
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
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in parameter assignment");
                    auto val_expr = parse_expression();
                    ParameterDef pdef(pname, std::move(val_expr), is_local, ptype);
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
                    if (mod && mod->referenced_wildcard_symbols.count(pname)) {
                        throw std::runtime_error("Declaration of '" + pname + "' conflicts with previous wildcard import reference per IEEE 1800-2023 section 26.3");
                    }
                    mod->parameters.push_back(std::move(pdef));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
                return true;
            }

            if (current.type == TokenType::TOKEN_INPUT || current.type == TokenType::TOKEN_OUTPUT || current.type == TokenType::TOKEN_INOUT ||
                (current.type == TokenType::TOKEN_REF || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "ref"))) {
                std::string dir = current.text;
                advance();
                bool is_var_port = false;
                if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var") {
                    is_var_port = true;
                    advance();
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
                } else if (current.type == TokenType::TOKEN_REAL || (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "real" || current.text == "realtime"))) {
                    is_real_port = true;
                    port_user_type = "real";
                    port_kind = NetKind::VAR;
                    advance();
                } else if (current.type == TokenType::TOKEN_SHORTREAL || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortreal")) {
                    is_shortreal_port = true;
                    port_user_type = "shortreal";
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

                std::unique_ptr<ExpressionNode> msb = nullptr;
                std::unique_ptr<ExpressionNode> lsb = nullptr;
                if (match(TokenType::TOKEN_LBRACKET)) {
                    msb = parse_expression();
                    expect(TokenType::TOKEN_COLON, "Expected ':' in range");
                    lsb = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                } else if (is_chandle_port || is_semaphore_port || is_mailbox_port || is_string_port || is_real_port) {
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
                while (true) {
                    std::string pname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier");
                    std::vector<AstDimension> port_unpacked_dims;
                    while (match(TokenType::TOKEN_LBRACKET)) {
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
                        port_unpacked_dims.push_back(std::move(ad));
                    }
                    bool found = false;
                    for (auto& p : mod->ports) {
                        if (p.name == pname) {
                            p.direction = dir;
                            p.is_signed = is_signed_port;
                            p.net_kind = port_kind;
                            if (msb) p.msb_expr = msb->clone();
                            if (lsb) p.lsb_expr = lsb->clone();
                            if (!port_unpacked_dims.empty()) {
                                p.is_array = true;
                                p.unpacked_dimensions = port_unpacked_dims;
                            }
                            if (is_chandle_port) {
                                p.is_chandle = true;
                                p.type_name = "chandle";
                            }
                            if (is_semaphore_port) {
                                p.is_semaphore = true;
                                p.type_name = "semaphore";
                            }
                            if (is_mailbox_port) {
                                p.is_mailbox = true;
                                p.type_name = "mailbox";
                            }
                            if (is_string_port) {
                                p.type_name = "string";
                            }
                            if (is_real_port) {
                                p.type_name = "real";
                            }
                            if (is_shortreal_port) {
                                p.type_name = "shortreal";
                            }
                            if (port_user_type == "bit") {
                                p.is_2state = true;
                                p.type_name = "bit";
                            }
                            if (p.type_name.empty() && !port_user_type.empty()) {
                                p.type_name = port_user_type;
                            }
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        PortNode port_decl(pname, dir, msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_port, port_kind);
                        if (!port_unpacked_dims.empty()) {
                            port_decl.is_array = true;
                            port_decl.unpacked_dimensions = port_unpacked_dims;
                        }
                        if (is_chandle_port) {
                            port_decl.is_chandle = true;
                            port_decl.type_name = "chandle";
                        }
                        if (is_semaphore_port) {
                            port_decl.is_semaphore = true;
                            port_decl.type_name = "semaphore";
                        }
                        if (is_mailbox_port) {
                            port_decl.is_mailbox = true;
                            port_decl.type_name = "mailbox";
                        }
                        if (is_string_port) {
                            port_decl.type_name = "string";
                        }
                        if (is_real_port) {
                            port_decl.type_name = "real";
                        }
                        if (is_shortreal_port) {
                            port_decl.type_name = "shortreal";
                        }
                        if (port_user_type == "bit") {
                            port_decl.is_2state = true;
                            port_decl.type_name = "bit";
                        }
                        if (port_decl.type_name.empty() && !port_user_type.empty()) {
                            port_decl.type_name = port_user_type;
                        }
                        mod->ports.push_back(std::move(port_decl));
                    }
                    if (match(TokenType::TOKEN_EQUAL)) {
                        auto init_expr = parse_expression();
                        for (auto& p : mod->ports) {
                            if (p.name == pname) {
                                p.default_value = init_expr->clone();
                                break;
                            }
                        }
                        if (port_kind == NetKind::VAR || dir == "output" || dir == "reg") {
                            auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                            init_proc->is_decl_init = true;
                            init_proc->body.push_back(std::make_unique<BlockingAssignNode>(pname, init_expr->clone()));
                            mod->processes.push_back(std::move(init_proc));
                        } else {
                            auto ca = std::make_unique<ContinuousAssignNode>(pname, init_expr->clone());
                            mod->continuous_assigns.push_back(std::move(ca));
                        }
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after port declaration");
                return true;
            }

            if (current.type == TokenType::TOKEN_EVENT) {
                advance();
                while (true) {
                    std::string ev_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected event identifier");
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    }
                    mod->events.push_back(ev_name);
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after event declaration");
                return true;
            }

            if (current.type == TokenType::TOKEN_TYPEDEF) {
                auto td = parse_typedef();
                if (td && td->enum_type) {
                    for (const auto& m : td->enum_type->members) {
                        ParameterDef pdef;
                        pdef.name = m.first;
                        pdef.default_expr = std::make_unique<NumberNode>(m.second.aval, m.second.bval, td->enum_type->base_width);
                        if (mod && mod->referenced_wildcard_symbols.count(pdef.name)) {
                            throw std::runtime_error("Declaration of '" + pdef.name + "' conflicts with previous wildcard import reference per IEEE 1800-2023 section 26.3");
                        }
                    mod->parameters.push_back(std::move(pdef));
                    }
                }
                if (td && !td->base_type.empty()) {
                    mod->simple_typedefs[td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
                }
                if (td) mod->typedefs.push_back(std::move(td));
                return true;
            }


        if (current.type == TokenType::TOKEN_COVERGROUP) {
                auto cg = parse_covergroup();
                if (cg) {
                    std::string cg_name = cg->name;
                    std::shared_ptr<CovergroupNode> scg = std::move(cg);
                    covergroup_map[cg_name] = scg;
                    mod->covergroup_map[cg_name] = scg.get();
                    mod->covergroups.push_back(scg);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "restrict") {
                advance();
                if (match(TokenType::TOKEN_PROPERTY)) {}
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after restrict property");
                int depth = 1;
                while (depth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LPAREN) depth++;
                    else if (current.type == TokenType::TOKEN_RPAREN) depth--;
                    advance();
                }
                match(TokenType::TOKEN_SEMICOLON);
                return true;
            }

            if (current.type == TokenType::TOKEN_PROPERTY) {
                auto prop = parse_property();
                if (prop) {
                    std::string pname = prop->name;
                    std::shared_ptr<PropertyNode> sprop = std::move(prop);
                    property_map[pname] = sprop;
                    mod->property_map[pname] = sprop.get();
                    mod->properties.push_back(sprop);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_SEQUENCE) {
                auto seq = parse_sequence();
                if (seq) {
                    std::string sname = seq->name;
                    std::shared_ptr<SequenceNode> sseq = std::move(seq);
                    sequence_map[sname] = sseq;
                    mod->sequence_map[sname] = sseq.get();
                    mod->sequences.push_back(sseq);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_VIRTUAL && peek_token().type == TokenType::TOKEN_CLASS) {
                advance(); // consume 'virtual'
                auto cls = parse_class(false, true);
                if (cls) {
                    std::shared_ptr<ClassNode> scls = std::move(cls);
                    class_map[scls->name] = scls;
                    mod->class_map[scls->name] = scls.get();
                    mod->classes.push_back(scls);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_INTERFACE && peek_token().type == TokenType::TOKEN_CLASS) {
                advance(); // consume 'interface'
                auto cls = parse_class(true);
                if (cls) {
                    std::shared_ptr<ClassNode> scls = std::move(cls);
                    class_map[scls->name] = scls;
                    mod->class_map[scls->name] = scls.get();
                    mod->classes.push_back(scls);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_CLASS) {
                auto cls = parse_class();
                if (cls) {
                    std::shared_ptr<ClassNode> scls = std::move(cls);
                    class_map[scls->name] = scls;
                    mod->class_map[scls->name] = scls.get();
                    mod->classes.push_back(scls);
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_CONSTRAINT) {
                advance();
                if (match(TokenType::TOKEN_STATIC)) {}
                std::string class_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected class name in out-of-block constraint");
                expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after class name");
                std::string cname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected constraint name");
                expect(TokenType::TOKEN_LBRACE, "Expected '{' after constraint name");
                int cdepth = 1;
                while (cdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LBRACE) cdepth++;
                    else if (current.type == TokenType::TOKEN_RBRACE) cdepth--;
                    advance();
                }
                return true;
            }

            if (current.type == TokenType::TOKEN_IDENTIFIER && is_covergroup(current.text)) {
                std::string cg_type = current.text;
                advance();
                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected covergroup handle identifier");
                    auto msb = std::make_unique<NumberNode>(63, 32);
                    auto lsb = std::make_unique<NumberNode>(0, 32);
                    PortNode sig(signame, "internal", std::move(msb), std::move(lsb), false, NetKind::VAR);
                    sig.is_covergroup_handle = true;
                    sig.covergroup_type_name = cg_type;
                    sig.type_name = cg_type;
                    mod->signals.push_back(std::move(sig));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after covergroup handle declaration");
                return true;
            }

            if ((current.type == TokenType::TOKEN_STATIC || current.type == TokenType::TOKEN_AUTOMATIC) &&
                peek_token().type != TokenType::TOKEN_FUNCTION &&
                peek_token().type != TokenType::TOKEN_TASK) {
                advance(); // consume optional static/automatic lifetime qualifier
            }
            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "const") {
                advance(); // consume optional const modifier
            }

            std::string maybe_cls_ident = current.text;
            if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
                maybe_cls_ident += "::" + peek_token_n(2).text;
            }
            if (current.type == TokenType::TOKEN_IDENTIFIER && 
                ((peek_token().type != TokenType::TOKEN_COLON_COLON && is_class(current.text)) || 
                 (peek_token().type == TokenType::TOKEN_COLON_COLON && is_class(maybe_cls_ident)))) {
                std::string class_type = parse_class_type_and_specialize();
                while (match(TokenType::TOKEN_COLON_COLON)) {
                    class_type += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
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
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing net delay");
                    } else {
                        parse_expression();
                    }
                }
                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected class handle identifier");
                    std::vector<AstDimension> unpacked_dims;
                    bool is_arr = false;
                    bool is_dyn = false;
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        is_arr = true;
                        if (match(TokenType::TOKEN_RBRACKET)) {
                            is_dyn = true;
                            continue;
                        }
                        if (match(TokenType::TOKEN_DOLLAR)) {
                            if (match(TokenType::TOKEN_COLON)) parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in queue dimension");
                            continue;
                        }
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
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        parse_expression();
                    }
                    auto msb = std::make_unique<NumberNode>(63, 32);
                    auto lsb = std::make_unique<NumberNode>(0, 32);
                    PortNode sig(signame, "internal", std::move(msb), std::move(lsb), false, NetKind::VAR);
                    sig.is_class_handle = true;
                    sig.class_type_name = class_type;
                    sig.type_name = class_type;
                    sig.is_array = is_arr;
                    sig.is_dynamic_array = is_dyn;
                    sig.unpacked_dimensions = std::move(unpacked_dims);
                    mod->signals.push_back(std::move(sig));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after class handle declaration");
                return true;
            }

            if (match(TokenType::TOKEN_VIRTUAL)) {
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
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing net delay");
                    } else {
                        parse_expression();
                    }
                }
                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected virtual interface variable name");
                    std::vector<AstDimension> unpacked_dims;
                    bool is_arr = false;
                    while (match(TokenType::TOKEN_LBRACKET)) {
                        is_arr = true;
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
                    std::unique_ptr<ExpressionNode> init_expr = nullptr;
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        init_expr = parse_expression();
                    }
                    auto msb = std::make_unique<NumberNode>(63, 32);
                    auto lsb = std::make_unique<NumberNode>(0, 32);
                    PortNode sig(signame, "internal", std::move(msb), std::move(lsb), false, NetKind::VAR);
                    sig.is_virtual_interface = true;
                    sig.interface_name = iface_name;
                    sig.modport_name = modport_name;
                    sig.type_name = iface_name;
                    sig.is_array = is_arr;
                    sig.unpacked_dimensions = std::move(unpacked_dims);
                    if (init_expr) {
                        sig.default_value = init_expr->clone();
                        sig.net_kind = NetKind::VAR;
                        auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                        init_proc->is_decl_init = true;
                        init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                        mod->processes.push_back(std::move(init_proc));
                    }
                    mod->signals.push_back(std::move(sig));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after virtual interface declaration");
                return true;
            }

            if ((current.type == TokenType::TOKEN_STATIC || current.type == TokenType::TOKEN_AUTOMATIC) &&
                peek_token().type != TokenType::TOKEN_FUNCTION &&
                peek_token().type != TokenType::TOKEN_TASK) {
                advance(); // consume optional static/automatic lifetime qualifier
            }
            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "const") {
                advance(); // consume optional const modifier
            }

            if (match(TokenType::TOKEN_NETTYPE)) {
                std::string base_t = current.text;
                advance();
                std::string net_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected nettype name");
                if (match(TokenType::TOKEN_WITH)) {
                    std::string res_fn = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected resolution function name");
                } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "with") {
                    advance();
                    std::string res_fn = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected resolution function name");
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after nettype declaration");
                return true;
            }

            if (match(TokenType::TOKEN_SPECPARAM)) {
                while (true) {
                    std::string sname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected specparam identifier");
                    expect(TokenType::TOKEN_EQUAL, "Expected '=' in specparam");
                    auto val = parse_expression();
                    mod->parameters.push_back(ParameterDef(sname, std::move(val), true));
                    mod->specparam_names.insert(sname);
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after specparam");
                return true;
            }

            bool has_var_kw = (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "var");
            if (has_var_kw) advance();
            if (has_var_kw || current.type == TokenType::TOKEN_TYPE) {
                if (current.type == TokenType::TOKEN_TYPE) {
                    TypeInferenceResult inf = parse_type_spec_from_type_op();
                    auto msb = inf.msb ? inf.msb->clone() : std::make_unique<NumberNode>(inf.width > 0 ? inf.width - 1 : 0, 32);
                    auto lsb = inf.lsb ? inf.lsb->clone() : std::make_unique<NumberNode>(0, 32);

                    while (true) {
                        std::string signame = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                        PortNode sig(signame, "internal", msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, inf.is_signed, NetKind::VAR);
                        sig.type_name = inf.type_name;
                        sig.is_class_handle = inf.is_class_handle;
                        sig.class_type_name = inf.class_type_name;
                        sig.is_covergroup_handle = inf.is_covergroup_handle;
                        sig.covergroup_type_name = inf.covergroup_type_name;
                        sig.is_virtual_interface = inf.is_virtual_interface;
                        sig.interface_name = inf.interface_name;
                        sig.modport_name = inf.modport_name;

                        if (match(TokenType::TOKEN_EQUAL)) {
                            auto init_expr = parse_expression();
                            if (dynamic_cast<NewArrayNode*>(init_expr.get()) && !sig.is_dynamic_array) {
                                throw std::runtime_error("The new[] operator can only be applied to dynamic arrays per IEEE 1800-2023 section 7.5");
                            }
                            sig.default_value = init_expr->clone();
                            auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                            init_proc->is_decl_init = true;
                            init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                            mod->processes.push_back(std::move(init_proc));
                        }

                        mod->signals.push_back(std::move(sig));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
                    return true;
                }
            }

            if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
                auto struct_node = parse_struct_or_union_body();
                std::string anon_type = "__anon_struct_or_union_" + std::to_string(anon_struct_counter++);
                struct_typedef_map[anon_type] = struct_node;
                mod->struct_typedefs[anon_type] = struct_node;
                mod->typedefs.push_back(std::make_unique<TypedefNode>(anon_type, struct_node));
                if (struct_node->is_packed && struct_node->total_width > 0) {
                    VariableDimMetadata svdm;
                    svdm.name = anon_type;
                    svdm.dimensions.push_back(ArrayDimInfo{(int64_t)struct_node->total_width - 1, 0, false});
                    svdm.unpacked_dims = 0;
                    svdm.is_vector_or_array = true;
                    global_type_dimensions[anon_type] = svdm;
                    mod->type_dimensions[anon_type] = svdm;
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

                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                    auto msb = std::make_unique<NumberNode>(struct_node->total_width > 0 ? struct_node->total_width - 1 : 0, 32);
                    auto lsb = std::make_unique<NumberNode>(0, 32);
                    PortNode sig(signame, "internal", std::move(msb), std::move(lsb), struct_node->is_signed, NetKind::VAR);
                    sig.type_name = anon_type;
                    sig.packed_dimensions = packed_dims;

                    while (match(TokenType::TOKEN_LBRACKET)) {
                        if (match(TokenType::TOKEN_DOLLAR)) {
                            sig.is_queue = true;
                            if (match(TokenType::TOKEN_COLON)) {
                                sig.queue_bound_expr = parse_expression();
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            continue;
                        } else if (match(TokenType::TOKEN_RBRACKET)) {
                            sig.is_dynamic_array = true;
                            continue;
                        } else if (is_assoc_key_token(current)) {
                            sig.is_associative_array = true;
                            parse_assoc_key_type(sig.assoc_key_type, sig.assoc_key_width);
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                            continue;
                        } else {
                            sig.is_array = true;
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
                            sig.unpacked_dimensions.push_back(std::move(ad));
                        }
                    }
                    if (!sig.unpacked_dimensions.empty()) {
                        sig.bound1_expr = sig.unpacked_dimensions[0].left_expr->clone();
                        if (sig.unpacked_dimensions[0].right_expr) {
                            sig.bound2_expr = sig.unpacked_dimensions[0].right_expr->clone();
                        }
                    }

                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        auto init_expr = parse_expression();
                        sig.default_value = init_expr->clone();
                        sig.net_kind = NetKind::VAR;
                        auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                        init_proc->is_decl_init = true;
                        init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                        mod->processes.push_back(std::move(init_proc));
                    }
                    mod->signals.push_back(std::move(sig));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
                return true;
            }

            if (current.type == TokenType::TOKEN_ENUM) {
                advance(); // consume enum
                uint32_t e_width = 32;
                bool e_signed = true;
                std::string e_base = "int";
                // Optional signedness prefix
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

                // Optional signedness suffix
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
                bool prev_had_xz = false;
                std::unordered_set<uint64_t> seen_enum_vals;
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    std::string mname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected enum member identifier");
                    bool is_seq = false;
                    int64_t seq_start = 0, seq_end = 0;
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        is_seq = true;
                        auto l = parse_expression();
                        if (match(TokenType::TOKEN_COLON)) {
                            auto r = parse_expression();
                            if (expr_has_xz(l.get()) || expr_has_xz(r.get())) {
                                throw std::runtime_error("Undefined sequence count in enum is an error per IEEE 1800-2023 section 6.19");
                            }
                            try {
                                seq_start = eval_const_expr(l.get());
                                seq_end = eval_const_expr(r.get());
                            } catch (...) {}
                        } else {
                            if (expr_has_xz(l.get())) {
                                throw std::runtime_error("Undefined sequence count in enum is an error per IEEE 1800-2023 section 6.19");
                            }
                            int64_t cnt = 0;
                            try {
                                cnt = eval_const_expr(l.get());
                            } catch (...) {}
                            if (cnt <= 0) {
                                throw std::runtime_error("A zero or negative sequence count in enum is an error per IEEE 1800-2023 section 6.19");
                            }
                            seq_start = 0; seq_end = cnt - 1;
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in enum sequence");
                    }
                    bool has_eq = false;
                    bool curr_had_xz = false;
                    uint64_t current_bval = 0;
                    if (match(TokenType::TOKEN_EQUAL)) {
                        has_eq = true;
                        auto val_expr = parse_expression();
                        if (auto num = dynamic_cast<NumberNode*>(val_expr.get())) {
                            current_val = num->aval;
                            current_bval = num->bval;
                            if (num->explicit_size && num->width != e_width) {
                                throw std::runtime_error("If integer value expression is a sized literal constant, it shall be an error if the size is different from the enum base type per IEEE 1800-2023 6.19");
                            }
                            if (!num->explicit_size && num->width > e_width && e_width < 64) {
                                uint64_t msb_a = (num->aval >> (e_width - 1)) & 1ULL;
                                uint64_t msb_b = (num->bval >> (e_width - 1)) & 1ULL;
                                for (uint32_t b = e_width; b < num->width && b < 64; ++b) {
                                    uint64_t cur_a = (num->aval >> b) & 1ULL;
                                    uint64_t cur_b = (num->bval >> b) & 1ULL;
                                    if (cur_a != msb_a || cur_b != msb_b) {
                                        throw std::runtime_error("If integer value expression is an unsized literal constant, it shall be an error if trimmed bits do not match MSB per IEEE 1800-2023 6.19");
                                    }
                                }
                            }
                            if (num->bval != 0) {
                                curr_had_xz = true;
                                if (e_base == "bit" || e_base == "byte" || e_base == "int" || e_base == "shortint" || e_base == "longint") {
                                    throw std::runtime_error("An enumerated name with x or z assignments assigned to an enum with 2-state declaration shall be a syntax error per IEEE 1800-2023 6.19");
                                }
                            }
                        } else {
                            if (expr_has_xz(val_expr.get())) {
                                curr_had_xz = true;
                                if (e_base == "bit" || e_base == "byte" || e_base == "int" || e_base == "shortint" || e_base == "longint") {
                                    throw std::runtime_error("An enumerated name with x or z assignments assigned to an enum with 2-state declaration shall be a syntax error per IEEE 1800-2023 6.19");
                                }
                            }
                            try {
                                current_val = eval_const_expr(val_expr.get());
                                current_bval = 0;
                            } catch (...) {
                                throw std::runtime_error("Enum value expression must be an elaboration-time constant expression per IEEE 1800-2023 section 6.19");
                            }
                        }
                    } else {
                        current_bval = 0;
                        if (prev_had_xz) {
                            throw std::runtime_error("An unassigned enumerated name that follows an enum name with x or z assignments shall be a syntax error per IEEE 1800-2023 6.19");
                        }
                    }
                    if (!e_signed && e_width < 64) {
                        uint64_t max_val = (1ULL << e_width) - 1;
                        if (current_val > max_val) {
                            throw std::runtime_error("Enum value exceeds range of base type per IEEE 1800-2023 section 6.19");
                        }
                    }
                    if (!curr_had_xz) {
                        if (seen_enum_vals.count(current_val)) {
                            throw std::runtime_error("Duplicate enum value in enum declaration per IEEE 1800-2023 section 6.19");
                        }
                        seen_enum_vals.insert(current_val);
                    }
                    prev_had_xz = curr_had_xz;
                    if (is_seq) {
                        int64_t step = (seq_start <= seq_end) ? 1 : -1;
                        for (int64_t idx = seq_start; ; idx += step) {
                            std::string s_name = mname + std::to_string(idx);
                            LogicVal mval(e_width, current_val, current_bval);
                            enum_node->members.push_back({s_name, mval});
                            ParameterDef pdef;
                            pdef.name = s_name;
                            pdef.is_signed = e_signed;
                            pdef.default_expr = std::make_unique<NumberNode>(mval.aval, mval.bval, e_width, e_signed);
                            if (mod && mod->referenced_wildcard_symbols.count(pdef.name)) {
                                throw std::runtime_error("Declaration of '" + pdef.name + "' conflicts with previous wildcard import reference per IEEE 1800-2023 section 26.3");
                            }
                            mod->parameters.push_back(std::move(pdef));
                            current_val++;
                            current_bval = 0;
                            if (idx == seq_end) break;
                        }
                    } else {
                        LogicVal mval(e_width, current_val, current_bval);
                        enum_node->members.push_back({mname, mval});
                        ParameterDef pdef;
                        pdef.name = mname;
                        pdef.is_signed = e_signed;
                        pdef.default_expr = std::make_unique<NumberNode>(mval.aval, mval.bval, e_width, e_signed);
                        if (mod && mod->referenced_wildcard_symbols.count(pdef.name)) {
                            throw std::runtime_error("Declaration of '" + pdef.name + "' conflicts with previous wildcard import reference per IEEE 1800-2023 section 26.3");
                        }
                    mod->parameters.push_back(std::move(pdef));
                        current_val++;
                        current_bval = 0;
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing enum member list");

                std::string anon_enum_name = "__anon_enum_" + std::to_string(anon_struct_counter++);
                typedef_map[anon_enum_name] = enum_node;
                mod->enum_typedefs[anon_enum_name] = enum_node;
                mod->typedefs.push_back(std::make_unique<TypedefNode>(anon_enum_name, enum_node));

                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                    auto msb = std::make_unique<NumberNode>(e_width > 0 ? e_width - 1 : 0, 32);
                    auto lsb = std::make_unique<NumberNode>(0, 32);
                    PortNode sig(signame, "internal", std::move(msb), std::move(lsb), e_signed, NetKind::VAR);
                    sig.type_name = anon_enum_name;
                    sig.is_2state = (e_base == "bit" || e_base == "int" || e_base == "byte" || e_base == "shortint" || e_base == "longint");
                    if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                        auto init_expr = parse_expression();
                        sig.default_value = init_expr->clone();
                        sig.net_kind = NetKind::VAR;
                        auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                        init_proc->is_decl_init = true;
                        init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                        mod->processes.push_back(std::move(init_proc));
                    }
                    mod->signals.push_back(std::move(sig));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after enum signal declaration");
                return true;
            }

            std::string mod_sig_type = "";
            if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
                std::string p_name = current.text;
                advance(); // consume package identifier
                advance(); // consume '::'
                std::string t_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected type identifier after '::'");
                mod_sig_type = p_name + "::" + t_name;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && (is_typedef(current.text) || is_simple_typedef(current.text) || is_unpacked_array_typedef(current.text) || find_type_dim_metadata(current.text) != nullptr || is_module_type_parameter(current.text))) {
                mod_sig_type = current.text;
                advance();
            }

            if (!mod_sig_type.empty()) {
                std::string type_name = resolve_imported_type_name(mod_sig_type);
                auto enum_info = get_enum_typedef(type_name);
                auto struct_info = get_struct_typedef(type_name);
                const UnpackedArrayTypedef* uarr_info = get_unpacked_array_typedef(type_name);
                const VariableDimMetadata* dim_meta = find_type_dim_metadata(type_name);
                SimpleTypedef smp_info;
                bool has_smp = get_simple_typedef(type_name, smp_info);

                uint32_t width = uarr_info ? uarr_info->elem_width : (struct_info ? struct_info->total_width : (enum_info ? enum_info->base_width : (has_smp ? smp_info.width : 32)));
                if (dim_meta) {
                    uint32_t pw = 1;
                    for (const auto& d : dim_meta->dimensions) {
                        if (!d.is_unpacked) pw *= (uint32_t)d.size();
                    }
                    if (pw > 1) width = pw;
                }
                bool is_signed_sig = uarr_info ? uarr_info->elem_signed : (struct_info ? struct_info->is_signed : (enum_info ? enum_info->is_signed : (has_smp ? smp_info.is_signed : false)));

                std::vector<AstDimension> packed_dims;
                while (match(TokenType::TOKEN_LBRACKET)) {
                    if (match(TokenType::TOKEN_DOLLAR)) {
                        throw std::runtime_error("A packed dimension cannot be a queue '$' per IEEE 1800-2023 §7.4");
                    }
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                    } else {
                        if (auto num = dynamic_cast<NumberNode*>(l.get())) {
                            if (!num->is_real && !num->is_unknown() && num->aval == 0) {
                                throw std::runtime_error("[CAS-DIM] Packed dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                            }
                        }
                        r = std::make_unique<NumberNode>(0, 32);
                        l = std::make_unique<BinaryOpNode>("-", std::move(l), std::make_unique<NumberNode>(1, 32));
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                    AstDimension ad;
                    ad.left_expr = l->clone();
                    ad.right_expr = r->clone();
                    ad.is_single = false;
                    packed_dims.push_back(std::move(ad));
                }

                auto msb = std::make_unique<NumberNode>(width > 0 ? width - 1 : 0, 32);
                auto lsb = std::make_unique<NumberNode>(0, 32);

                NetKind udt_kind = enum_info ? NetKind::VAR : NetKind::WIRE;
                while (true) {
                    std::string signame = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                    PortNode sig(signame, "internal", msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_sig, udt_kind);
                    sig.type_name = type_name;
                    sig.packed_dimensions = packed_dims;
                    if (uarr_info) {
                        if (uarr_info->is_dynamic_array) {
                            sig.is_dynamic_array = true;
                        } else {
                            sig.is_array = true;
                            AstDimension ad;
                            ad.left_expr = std::make_unique<NumberNode>(uarr_info->array_size, 32);
                            ad.right_expr = nullptr;
                            ad.is_single = true;
                            sig.unpacked_dimensions.push_back(std::move(ad));
                            sig.bound1_expr = std::make_unique<NumberNode>(uarr_info->start_idx, 32);
                            sig.bound2_expr = std::make_unique<NumberNode>(uarr_info->end_idx, 32);
                        }
                    } else if (dim_meta && dim_meta->unpacked_dims > 0) {
                        sig.is_array = true;
                        for (const auto& d : dim_meta->dimensions) {
                            if (d.is_unpacked) {
                                AstDimension ad;
                                ad.left_expr = std::make_unique<NumberNode>(d.size(), 32);
                                ad.right_expr = nullptr;
                                ad.is_single = true;
                                sig.unpacked_dimensions.push_back(std::move(ad));
                            }
                        }
                    }

                    while (match(TokenType::TOKEN_LBRACKET)) {
                        if (match(TokenType::TOKEN_DOLLAR)) {
                            sig.is_queue = true;
                            if (match(TokenType::TOKEN_COLON)) {
                                sig.queue_bound_expr = parse_expression();
                                if (auto un = dynamic_cast<UnaryOpNode*>(sig.queue_bound_expr.get())) {
                                    if (un->op == "-") throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a non-negative integral constant expression per IEEE 1800-2023 §7.10.1");
                                }
                                if (auto num = dynamic_cast<NumberNode*>(sig.queue_bound_expr.get())) {
                                    if (num->is_unknown() || num->is_real) throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a non-negative integral constant expression per IEEE 1800-2023 §7.10.1");
                                }
                                if (dynamic_cast<IdentifierNode*>(sig.queue_bound_expr.get())) {
                                    throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a constant expression per IEEE 1800-2023 §7.10.1");
                                }
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            continue;
                        } else if (match(TokenType::TOKEN_RBRACKET)) {
                            sig.is_dynamic_array = true;
                            continue;
                        } else if (is_assoc_key_token(current)) {
                            sig.is_associative_array = true;
                            parse_assoc_key_type(sig.assoc_key_type, sig.assoc_key_width);
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                            continue;
                        } else {
                            sig.is_array = true;
                            auto l = parse_expression();
                            std::unique_ptr<ExpressionNode> r = nullptr;
                            bool is_single = true;
                            if (match(TokenType::TOKEN_COLON)) {
                                r = parse_expression();
                                is_single = false;
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            if (is_single) {
                                if (auto un = dynamic_cast<UnaryOpNode*>(l.get())) {
                                    if (un->op == "-") throw std::runtime_error("[CAS-DIM] Array dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                                }
                                if (auto num = dynamic_cast<NumberNode*>(l.get())) {
                                    if (!num->is_real && !num->is_unknown() && num->aval == 0) throw std::runtime_error("[CAS-DIM] Array dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                                }
                            }
                            AstDimension ad;
                            ad.left_expr = std::move(l);
                            ad.right_expr = std::move(r);
                            ad.is_single = is_single;
                            sig.unpacked_dimensions.push_back(std::move(ad));
                        }
                    }
                    if (!sig.unpacked_dimensions.empty()) {
                        sig.bound1_expr = sig.unpacked_dimensions[0].left_expr->clone();
                        if (sig.unpacked_dimensions[0].right_expr) {
                            sig.bound2_expr = sig.unpacked_dimensions[0].right_expr->clone();
                        }
                    } else if (match(TokenType::TOKEN_REP_CONSEC)) {
                        sig.is_associative_array = true;
                        sig.assoc_key_type = "*";
                        sig.assoc_key_width = 64;
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                    }

                    if (match(TokenType::TOKEN_EQUAL)) {
                        auto init_expr = parse_expression();
                        if (dynamic_cast<NewArrayNode*>(init_expr.get()) && !sig.is_dynamic_array) {
                            throw std::runtime_error("The new[] operator can only be applied to dynamic arrays per IEEE 1800-2023 section 7.5");
                        }
                        sig.default_value = init_expr->clone();
                        sig.net_kind = NetKind::VAR;
                        auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                        init_proc->is_decl_init = true;
                        init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                        mod->processes.push_back(std::move(init_proc));
                    }

                    bool is_port = false;
                    for (auto& p : mod->ports) {
                        if (p.name == signame) {
                            p.is_signed = is_signed_sig;
                            p.net_kind = NetKind::VAR;
                            p.type_name = type_name;
                            if (msb) p.msb_expr = msb->clone();
                            if (lsb) p.lsb_expr = lsb->clone();
                            is_port = true;
                            break;
                        }
                    }
                    if (!is_port) {
                        for (const auto& existing : mod->signals) {
                            if (existing.name == signame) {
                                throw std::runtime_error("Identifier '" + signame + "' is already declared in module '" + mod->name + "' per IEEE 1800-2023 6.5");
                            }
                        }
                        mod->signals.push_back(std::move(sig));
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
                return true;
            }

            bool is_ident_int = (current.type == TokenType::TOKEN_IDENTIFIER && 
                                 (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "time" || current.text == "realtime"));
            bool is_ident_unsigned = (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned"));
            bool is_chandle_mod = (current.type == TokenType::TOKEN_CHANDLE || 
                                   (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "chandle"));
            bool is_semaphore_mod = (current.type == TokenType::TOKEN_SEMAPHORE || 
                                     (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "semaphore"));
            bool is_mailbox_mod = (current.type == TokenType::TOKEN_MAILBOX || 
                                   (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "mailbox"));
            bool is_ident_string_sig = (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "string");
            bool is_shortreal_sig = (current.type == TokenType::TOKEN_SHORTREAL || 
                                     (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortreal"));
            bool is_real_sig = (current.type == TokenType::TOKEN_REAL || is_shortreal_sig || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "realtime"));
            bool is_time_sig = (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "time");
            bool is_extra_net = (current.type == TokenType::TOKEN_INTERCONNECT ||
                                 (current.type == TokenType::TOKEN_IDENTIFIER && 
                                  (current.text == "interconnect" || current.text == "uwire" || 
                                   current.text == "tri0" || current.text == "tri1" || 
                                   current.text == "triand" || current.text == "trior" || 
                                   current.text == "supply0" || current.text == "supply1")));

            if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_WIRE || 
                current.type == TokenType::TOKEN_WAND  || current.type == TokenType::TOKEN_WOR  || 
                current.type == TokenType::TOKEN_TRI   || is_extra_net ||
                current.type == TokenType::TOKEN_REG   || current.type == TokenType::TOKEN_INTEGER || 
                current.type == TokenType::TOKEN_BIT   || current.type == TokenType::TOKEN_REAL ||
                current.type == TokenType::TOKEN_SHORTREAL || is_shortreal_sig || is_real_sig || is_time_sig ||
                current.type == TokenType::TOKEN_SIGNED || is_ident_int || is_ident_string_sig || is_ident_unsigned || is_chandle_mod ||
                is_semaphore_mod || is_mailbox_mod) {
                
                bool explicit_signed = false;
                bool explicit_unsigned = false;
                if (current.type == TokenType::TOKEN_SIGNED) {
                    explicit_signed = true;
                    advance();
                } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
                    explicit_unsigned = true;
                    advance();
                }
                std::string int_type_name = "";
                bool is_int = (current.type == TokenType::TOKEN_INTEGER);
                if (current.type == TokenType::TOKEN_IDENTIFIER && 
                    (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint")) {
                    int_type_name = current.text;
                    is_int = true;
                }

                bool is_bit_type = (current.type == TokenType::TOKEN_BIT);
                bool is_explicit_net = (current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_WAND ||
                                        current.type == TokenType::TOKEN_WOR || current.type == TokenType::TOKEN_TRI || is_extra_net);
                NetKind sig_kind = NetKind::WIRE;
                if (is_chandle_mod || is_semaphore_mod || is_mailbox_mod || is_ident_string_sig) {
                    sig_kind = NetKind::VAR;
                } else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_BIT || is_int || is_real_sig || is_time_sig) {
                    sig_kind = NetKind::VAR;
                } else if (current.type == TokenType::TOKEN_WAND) {
                    sig_kind = NetKind::WAND;
                } else if (current.type == TokenType::TOKEN_WOR) {
                    sig_kind = NetKind::WOR;
                } else if (current.type == TokenType::TOKEN_TRI) {
                    sig_kind = NetKind::TRI;
                } else if (current.type == TokenType::TOKEN_WIRE || is_extra_net) {
                    sig_kind = NetKind::WIRE;
                }
                advance();
                if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
                    auto struct_node = parse_struct_or_union_body();
                    std::string anon_type = "__anon_struct_or_union_" + std::to_string(anon_struct_counter++);
                    struct_typedef_map[anon_type] = struct_node;
                    mod->struct_typedefs[anon_type] = struct_node;
                    mod->typedefs.push_back(std::make_unique<TypedefNode>(anon_type, struct_node));
                    if (struct_node->is_packed && struct_node->total_width > 0) {
                        VariableDimMetadata svdm;
                        svdm.name = anon_type;
                        svdm.dimensions.push_back(ArrayDimInfo{(int64_t)struct_node->total_width - 1, 0, false});
                        svdm.unpacked_dims = 0;
                        svdm.is_vector_or_array = true;
                        global_type_dimensions[anon_type] = svdm;
                        mod->type_dimensions[anon_type] = svdm;
                    }

                    while (true) {
                        std::string signame = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                        auto msb = std::make_unique<NumberNode>(struct_node->total_width > 0 ? struct_node->total_width - 1 : 0, 32);
                        auto lsb = std::make_unique<NumberNode>(0, 32);
                        PortNode sig(signame, "internal", std::move(msb), std::move(lsb), struct_node->is_signed, sig_kind);
                        sig.type_name = anon_type;
                        if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                            auto init_expr = parse_expression();
                            sig.default_value = init_expr->clone();
                            auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                            init_proc->is_decl_init = true;
                            init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                            mod->processes.push_back(std::move(init_proc));
                        }
                        mod->signals.push_back(std::move(sig));
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
                    return true;
                }
                Token peek_t = peek_token();
                bool is_followed_by_name = (peek_t.type == TokenType::TOKEN_IDENTIFIER ||
                                            peek_t.type == TokenType::TOKEN_SIGNED ||
                                            peek_t.type == TokenType::TOKEN_UNSIGNED ||
                                            peek_t.type == TokenType::TOKEN_LBRACKET);
                std::string udt_type_name = "";
                if (is_followed_by_name &&
                    (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
                     current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_INTEGER ||
                     current.type == TokenType::TOKEN_REAL || current.type == TokenType::TOKEN_SHORTREAL ||
                     (current.type == TokenType::TOKEN_IDENTIFIER &&
                      (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" ||
                       is_typedef(current.text) || is_simple_typedef(current.text) || is_unpacked_array_typedef(current.text) ||
                       find_type_dim_metadata(current.text) != nullptr || is_type_identifier(current.text))))) {
                    if (current.type == TokenType::TOKEN_REAL) is_real_sig = true;
                    if (current.type == TokenType::TOKEN_SHORTREAL) is_shortreal_sig = true;
                    if (current.type == TokenType::TOKEN_BIT) is_bit_type = true;
                    if (current.type == TokenType::TOKEN_INTEGER || current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint") {
                        is_int = true;
                        int_type_name = current.text;
                    } else if (current.type == TokenType::TOKEN_IDENTIFIER &&
                               (is_typedef(current.text) || is_simple_typedef(current.text) || is_unpacked_array_typedef(current.text) ||
                                find_type_dim_metadata(current.text) != nullptr || is_type_identifier(current.text))) {
                        udt_type_name = current.text;
                    }
                    advance();
                }
                bool is_vectored_decl = false;
                if (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "scalared" || current.text == "vectored")) {
                    if (current.text == "vectored") is_vectored_decl = true;
                    advance();
                }
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing net delay");
                    } else {
                        parse_expression();
                    }
                }
                if (is_mailbox_mod && match(TokenType::TOKEN_HASH)) {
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

                auto enum_info = !udt_type_name.empty() ? get_enum_typedef(udt_type_name) : nullptr;
                auto struct_info = !udt_type_name.empty() ? get_struct_typedef(udt_type_name) : nullptr;
                const UnpackedArrayTypedef* uarr_info = !udt_type_name.empty() ? get_unpacked_array_typedef(udt_type_name) : nullptr;
                const VariableDimMetadata* dim_meta = !udt_type_name.empty() ? find_type_dim_metadata(udt_type_name) : nullptr;
                SimpleTypedef smp_info;
                bool has_smp = !udt_type_name.empty() ? get_simple_typedef(udt_type_name, smp_info) : false;

                uint32_t udt_width = uarr_info ? uarr_info->elem_width : (struct_info ? struct_info->total_width : (enum_info ? enum_info->base_width : (has_smp ? smp_info.width : 32)));
                if (dim_meta) {
                    uint32_t pw = 1;
                    for (const auto& d : dim_meta->dimensions) {
                        if (!d.is_unpacked) pw *= (uint32_t)d.size();
                    }
                    if (pw > 1) udt_width = pw;
                }

                bool is_signed_sig = false;
                if (explicit_signed) is_signed_sig = true;
                else if (explicit_unsigned) is_signed_sig = false;
                else if (is_int) is_signed_sig = true;
                else if (!udt_type_name.empty()) {
                    is_signed_sig = uarr_info ? uarr_info->elem_signed : (struct_info ? struct_info->is_signed : (enum_info ? enum_info->is_signed : (has_smp ? smp_info.is_signed : false)));
                }

                std::vector<AstDimension> packed_dims;
                std::unique_ptr<ExpressionNode> msb = nullptr;
                std::unique_ptr<ExpressionNode> lsb = nullptr;
                while (match(TokenType::TOKEN_LBRACKET)) {
                    if (match(TokenType::TOKEN_DOLLAR)) {
                        throw std::runtime_error("A packed dimension cannot be a queue '$' per IEEE 1800-2023 §7.4");
                    }
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                    } else {
                        if (auto num = dynamic_cast<NumberNode*>(l.get())) {
                            if (!num->is_real && !num->is_unknown() && num->aval == 0) {
                                throw std::runtime_error("[CAS-DIM] Packed dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                            }
                        }
                        r = std::make_unique<NumberNode>(0, 32);
                        l = std::make_unique<BinaryOpNode>("-", std::move(l), std::make_unique<NumberNode>(1, 32));
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
                    AstDimension ad;
                    ad.left_expr = l->clone();
                    ad.right_expr = r->clone();
                    ad.is_single = false;
                    packed_dims.push_back(std::move(ad));
                    if (!msb) {
                        msb = std::move(l);
                        lsb = std::move(r);
                    }
                }
                if (packed_dims.empty()) {
                    if (!udt_type_name.empty()) {
                        msb = std::make_unique<NumberNode>(udt_width > 0 ? udt_width - 1 : 0, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    } else if (is_chandle_mod || is_semaphore_mod || is_mailbox_mod || is_ident_string_sig) {
                        msb = std::make_unique<NumberNode>(63, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    } else if (is_int) {
                        uint32_t iw = 32;
                        if (int_type_name == "byte") iw = 8;
                        else if (int_type_name == "shortint") iw = 16;
                        else if (int_type_name == "longint") iw = 64;
                        msb = std::make_unique<NumberNode>(iw - 1, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
                    } else if (is_real_sig || is_time_sig) {
                        uint32_t rw = is_shortreal_sig ? 32 : 64;
                        msb = std::make_unique<NumberNode>(rw - 1, 32);
                        lsb = std::make_unique<NumberNode>(0, 32);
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
                    std::string signame = current.text;
                    if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_IDENTIFIER) {
                        advance();
                    } else {
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
                    }
                    if (!is_explicit_net && !udt_type_name.empty()) {
                        sig_kind = NetKind::VAR;
                    }
                    PortNode sig(signame, "internal", msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_sig, sig_kind);
                    sig.packed_dimensions = packed_dims;
                    if (is_chandle_mod) {
                        sig.is_chandle = true;
                        sig.type_name = "chandle";
                    }
                    if (is_semaphore_mod) {
                        sig.is_semaphore = true;
                        sig.type_name = "semaphore";
                    }
                    if (is_mailbox_mod) {
                        sig.is_mailbox = true;
                        sig.type_name = "mailbox";
                    }
                    if (is_ident_string_sig) {
                        sig.type_name = "string";
                    }
                    if (is_bit_type) sig.type_name = "bit";
                    if (is_shortreal_sig) sig.type_name = "shortreal";
                    else if (is_real_sig) sig.type_name = "real";
                    if (!int_type_name.empty()) sig.type_name = int_type_name;
                    if (!udt_type_name.empty()) sig.type_name = udt_type_name;
                    if (sig.type_name == "bit" || sig.type_name == "byte" || sig.type_name == "shortint" || sig.type_name == "longint" || sig.type_name == "int") {
                        sig.is_2state = true;
                    }

                    while (match(TokenType::TOKEN_LBRACKET)) {
                        if (match(TokenType::TOKEN_DOLLAR)) {
                            sig.is_queue = true;
                            if (match(TokenType::TOKEN_COLON)) {
                                sig.queue_bound_expr = parse_expression();
                                if (auto un = dynamic_cast<UnaryOpNode*>(sig.queue_bound_expr.get())) {
                                    if (un->op == "-") throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a non-negative integral constant expression per IEEE 1800-2023 §7.10.1");
                                }
                                if (auto num = dynamic_cast<NumberNode*>(sig.queue_bound_expr.get())) {
                                    if (num->is_unknown() || num->is_real) throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a non-negative integral constant expression per IEEE 1800-2023 §7.10.1");
                                }
                                if (dynamic_cast<IdentifierNode*>(sig.queue_bound_expr.get())) {
                                    throw std::runtime_error("[CAS-QUEUE] Queue maximum bound must be a constant expression per IEEE 1800-2023 §7.10.1");
                                }
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            continue;
                        } else if (match(TokenType::TOKEN_RBRACKET)) {
                            sig.is_dynamic_array = true;
                            continue;
                        } else if (is_assoc_key_token(current)) {
                            sig.is_associative_array = true;
                            parse_assoc_key_type(sig.assoc_key_type, sig.assoc_key_width);
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                            continue;
                        } else {
                            sig.is_array = true;
                            auto l = parse_expression();
                            std::unique_ptr<ExpressionNode> r = nullptr;
                            bool is_single = true;
                            if (match(TokenType::TOKEN_COLON)) {
                                r = parse_expression();
                                is_single = false;
                            }
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                            if (is_single) {
                                if (auto un = dynamic_cast<UnaryOpNode*>(l.get())) {
                                    if (un->op == "-") throw std::runtime_error("[CAS-DIM] Array dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                                }
                                if (auto num = dynamic_cast<NumberNode*>(l.get())) {
                                    if (!num->is_real && !num->is_unknown() && num->aval == 0) throw std::runtime_error("[CAS-DIM] Array dimension size must be greater than 0 per IEEE 1800-2023 §7.4.2");
                                }
                            }
                            AstDimension ad;
                            ad.left_expr = std::move(l);
                            ad.right_expr = std::move(r);
                            ad.is_single = is_single;
                            sig.unpacked_dimensions.push_back(std::move(ad));
                        }
                    }
                    if (!sig.unpacked_dimensions.empty()) {
                        sig.bound1_expr = sig.unpacked_dimensions[0].left_expr->clone();
                        if (sig.unpacked_dimensions[0].right_expr) {
                            sig.bound2_expr = sig.unpacked_dimensions[0].right_expr->clone();
                        }
                    } else if (match(TokenType::TOKEN_REP_CONSEC)) {
                        sig.is_associative_array = true;
                        sig.assoc_key_type = "*";
                        sig.assoc_key_width = 64;
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                    }

                    if (match(TokenType::TOKEN_EQUAL)) {
                        auto init_expr = parse_expression();
                        if (dynamic_cast<NewArrayNode*>(init_expr.get()) && !sig.is_dynamic_array) {
                            throw std::runtime_error("The new[] operator can only be applied to dynamic arrays per IEEE 1800-2023 section 7.5");
                        }
                        sig.default_value = init_expr->clone();
                        if (is_explicit_net) {
                            auto ca = std::make_unique<ContinuousAssignNode>(signame, std::move(init_expr));
                            mod->continuous_assigns.push_back(std::move(ca));
                        } else {
                            sig.net_kind = NetKind::VAR;
                            auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                            init_proc->is_decl_init = true;
                            init_proc->body.push_back(std::make_unique<BlockingAssignNode>(signame, std::move(init_expr)));
                            mod->processes.push_back(std::move(init_proc));
                        }
                    }

                    bool is_port = false;
                    for (auto& p : mod->ports) {
                        if (p.name == signame) {
                            if (explicit_signed) p.is_signed = true;
                            else if (explicit_unsigned && !p.is_signed) p.is_signed = false;
                            else if (is_int) p.is_signed = true;
                            p.net_kind = sig_kind;
                            if (msb) p.msb_expr = msb->clone();
                            if (lsb) p.lsb_expr = lsb->clone();
                            if (is_chandle_mod) {
                                p.is_chandle = true;
                                p.type_name = "chandle";
                            }
                            if (is_semaphore_mod) {
                                p.is_semaphore = true;
                                p.type_name = "semaphore";
                            }
                            if (is_mailbox_mod) {
                                p.is_mailbox = true;
                                p.type_name = "mailbox";
                            }
                            if (is_shortreal_sig) p.type_name = "shortreal";
                            else if (is_real_sig) p.type_name = "real";
                            if (is_bit_type) { p.is_2state = true; p.type_name = "bit"; }
                            if (!int_type_name.empty()) p.type_name = int_type_name;
                            if (p.type_name.empty() && !udt_type_name.empty()) p.type_name = udt_type_name;
                            is_port = true;
                            break;
                        }
                    }
                    if (!is_port) {
                        for (const auto& existing : mod->signals) {
                            if (existing.name == signame) {
                                throw std::runtime_error("Identifier '" + signame + "' is already declared in module '" + mod->name + "' per IEEE 1800-2023 6.5");
                            }
                        }
                        sig.is_vectored = is_vectored_decl;
                        if (is_vectored_decl) mod->vectored_signals.insert(signame);
                        mod->signals.push_back(std::move(sig));
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
                return true;
            }

    return false;
}
