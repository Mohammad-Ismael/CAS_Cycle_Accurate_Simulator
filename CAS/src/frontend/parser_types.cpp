#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::shared_ptr<StructTypeNode> Parser::parse_struct_or_union_body() {
    bool is_union = (current.type == TokenType::TOKEN_UNION);
    advance(); // consume struct or union

    bool is_tagged = false;
    bool is_packed = false;
    bool is_signed = false;

    while (current.type == TokenType::TOKEN_TAGGED || current.type == TokenType::TOKEN_PACKED ||
           current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED) {
        if (match(TokenType::TOKEN_TAGGED)) is_tagged = true;
        else if (match(TokenType::TOKEN_PACKED)) is_packed = true;
        else if (match(TokenType::TOKEN_SIGNED)) is_signed = true;
        else if (match(TokenType::TOKEN_UNSIGNED)) is_signed = false;
    }

    expect(TokenType::TOKEN_LBRACE, "Expected '{' in struct or union declaration");
    auto struct_node = std::make_shared<StructTypeNode>();
    struct_node->is_packed = is_packed;
    struct_node->is_signed = is_signed;
    struct_node->is_union = is_union;
    struct_node->is_tagged = is_tagged;

    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
        if (match(TokenType::TOKEN_RAND) || match(TokenType::TOKEN_RANDC)) {
            // consume rand / randc qualifier inside struct
        }
        bool mem_signed = false;
        std::string mem_type = "logic";
        uint32_t field_width = 1;
        std::vector<std::pair<int64_t, int64_t>> member_packed_dims;
        std::shared_ptr<ExpressionNode> mem_msb_expr = nullptr;
        std::shared_ptr<ExpressionNode> mem_lsb_expr = nullptr;
        std::vector<std::pair<std::shared_ptr<ExpressionNode>, std::shared_ptr<ExpressionNode>>> mem_packed_exprs;

        std::shared_ptr<StructTypeNode> nested_st = nullptr;
        if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
            nested_st = parse_struct_or_union_body();
            std::string anon_st_name = "__anon_nested_struct_" + std::to_string(anon_struct_counter++);
            struct_typedef_map[anon_st_name] = nested_st;
            if (current_parsing_module) current_parsing_module->struct_typedefs[anon_st_name] = nested_st;
            else if (current_parsing_package) current_parsing_package->struct_typedefs[anon_st_name] = nested_st;
            else global_struct_typedefs[anon_st_name] = nested_st;
            mem_type = anon_st_name;
            field_width = nested_st->total_width;
            mem_signed = nested_st->is_signed;
        } else if (match(TokenType::TOKEN_VOID)) {
            mem_type = "void";
            field_width = 0;
        } else {
            if (match(TokenType::TOKEN_SIGNED)) {
                mem_signed = true;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed") {
                advance();
                mem_signed = true;
            } else if (match(TokenType::TOKEN_UNSIGNED)) {
                mem_signed = false;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned") {
                advance();
                mem_signed = false;
            }
            if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
                current.type == TokenType::TOKEN_WIRE  || current.type == TokenType::TOKEN_INTEGER ||
                current.type == TokenType::TOKEN_BIT   || current.type == TokenType::TOKEN_REAL ||
                current.type == TokenType::TOKEN_SHORTREAL || current.type == TokenType::TOKEN_STRING ||
                current.type == TokenType::TOKEN_CHANDLE ||
                (current.type == TokenType::TOKEN_IDENTIFIER &&
                 (current.text == "int" || current.text == "byte" || current.text == "bit" ||
                  current.text == "shortint" || current.text == "longint" || current.text == "time" ||
                  current.text == "real" || current.text == "shortreal" || current.text == "string" ||
                  current.text == "chandle"))) {
                mem_type = current.text;
                if (current.type == TokenType::TOKEN_INTEGER || current.text == "int" ||
                    current.text == "byte" || current.text == "shortint" || current.text == "longint") {
                    mem_signed = true;
                }
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && 
                       (is_type_identifier(current.text) || is_typedef(current.text) || 
                        global_packages.count(current.text) || peek_token().type == TokenType::TOKEN_COLON_COLON)) {
                mem_type = current.text;
                advance();
                while (match(TokenType::TOKEN_COLON_COLON)) {
                    mem_type += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
                }
            }
            if (match(TokenType::TOKEN_SIGNED)) {
                mem_signed = true;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed") {
                advance();
                mem_signed = true;
            } else if (match(TokenType::TOKEN_UNSIGNED)) {
                mem_signed = false;
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned") {
                advance();
                mem_signed = false;
            }

            auto en_def = get_enum_typedef(mem_type);
            auto st_def = get_struct_typedef(mem_type);
            SimpleTypedef smp_t;
            if (mem_type == "int" || mem_type == "integer") field_width = 32;
            else if (mem_type == "byte") field_width = 8;
            else if (mem_type == "shortint") field_width = 16;
            else if (mem_type == "longint" || mem_type == "time" || mem_type == "real" || mem_type == "chandle" || mem_type == "string") field_width = 64;
            else if (mem_type == "shortreal") field_width = 32;
            else if (get_simple_typedef(mem_type, smp_t)) { field_width = smp_t.width; mem_signed = smp_t.is_signed; }
            else if (en_def) { field_width = en_def->base_width; mem_signed = en_def->is_signed; }
            else if (st_def) { field_width = st_def->total_width; mem_signed = st_def->is_signed; }

            uint32_t total_member_width = (field_width > 0) ? field_width : 1;
            bool has_dim = false;
            uint64_t msb_v = 0, lsb_v = 0;
            while (match(TokenType::TOKEN_LBRACKET)) {
                has_dim = true;
                auto msb_e = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in member range");
                auto lsb_e = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member range");
                mem_packed_exprs.push_back({
                    msb_e ? std::shared_ptr<ExpressionNode>(msb_e->clone()) : nullptr,
                    lsb_e ? std::shared_ptr<ExpressionNode>(lsb_e->clone()) : nullptr
                });
                if (!mem_msb_expr && msb_e) {
                    mem_msb_expr = msb_e->clone();
                    if (lsb_e) mem_lsb_expr = lsb_e->clone();
                }
                auto check_ident_defined = [&](ExpressionNode* e) {
                    std::function<void(ExpressionNode*)> walk = [&](ExpressionNode* node) {
                        if (!node) return;
                        if (auto ma = dynamic_cast<MemberAccessNode*>(node)) {
                            return; // e.g. Cfg.NrCommitPorts
                        }
                        if (auto id = dynamic_cast<IdentifierNode*>(node)) {
                            bool found = false;
                            auto colon = id->name.find("::");
                            if (colon != std::string::npos) {
                                std::string pkg = id->name.substr(0, colon);
                                std::string item = id->name.substr(colon + 2);
                                auto pit = global_packages.find(pkg);
                                if (pit != global_packages.end() && pit->second->param_constants.count(item)) {
                                    found = true;
                                }
                            }
                            if (!found && current_parsing_module) {
                                for (const auto& p : current_parsing_module->parameters) {
                                    if (p.name == id->name || (colon == std::string::npos && id->name.rfind(p.name, 0) == 0)) { found = true; break; }
                                }
                            }
                            if (!found) {
                                for (const auto& kv : global_packages) {
                                    if (kv.second->param_constants.count(id->name)) { found = true; break; }
                                    if (colon != std::string::npos) {
                                        std::string item = id->name.substr(colon + 2);
                                        if (kv.second->param_constants.count(item)) { found = true; break; }
                                    }
                                }
                            }
                            if (!found) {
                                for (const auto& gp : global_parameters) {
                                    if (gp.name == id->name) { found = true; break; }
                                }
                            }
                            if (!found && current_parsing_package) {
                                if (current_parsing_package->param_constants.count(id->name)) found = true;
                            }
                            if (!found) {
                                throw std::runtime_error("Undefined parameter or identifier '" + id->name + "' in struct/union member range per IEEE 1800-2023 6.18");
                            }
                        } else if (auto bin = dynamic_cast<BinaryOpNode*>(node)) {
                            walk(bin->lhs.get()); walk(bin->rhs.get());
                        } else if (auto un = dynamic_cast<UnaryOpNode*>(node)) {
                            walk(un->operand.get());
                        }
                    };
                    walk(e);
                };
                check_ident_defined(msb_e.get());
                check_ident_defined(lsb_e.get());
                bool ok = false;
                try {
                    msb_v = eval_const_expr(msb_e.get());
                    lsb_v = eval_const_expr(lsb_e.get());
                    ok = true;
                } catch (...) {
                    if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                        if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                            msb_v = nm->aval;
                            lsb_v = nl->aval;
                            ok = true;
                        }
                    }
                }
                if (!ok) {
                    throw std::runtime_error("Undefined parameter or expression in struct/union member range per IEEE 1800-2023 6.18");
                }
                uint32_t dim_w = 1;
                if (ok) {
                    dim_w = (msb_v >= lsb_v) ? (uint32_t)(msb_v - lsb_v + 1) : (uint32_t)(lsb_v - msb_v + 1);
                    member_packed_dims.push_back({(int64_t)msb_v, (int64_t)lsb_v});
                }
                total_member_width *= dim_w;
            }
            if (has_dim) {
                field_width = total_member_width;
            }
        }

        while (true) {
            std::string mem_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected member identifier");
            uint32_t unpacked_mult = 1;
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_DOLLAR)) {
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member queue dimension");
                    field_width = 64;
                    break;
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    field_width = 64;
                    break;
                } else if (match(TokenType::TOKEN_STAR)) {
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member associative array dimension");
                    field_width = 64;
                    break;
                } else if (is_assoc_key_token(current)) {
                    std::string k_type;
                    uint32_t k_width = 0;
                    parse_assoc_key_type(k_type, k_width);
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member associative array dimension");
                    field_width = 64;
                    break;
                } else {
                    auto u_msb = parse_expression();
                    uint64_t u_dim = 1;
                    if (match(TokenType::TOKEN_COLON)) {
                        auto u_lsb = parse_expression();
                        try {
                            uint64_t u_m = eval_const_expr(u_msb.get());
                            uint64_t u_l = eval_const_expr(u_lsb.get());
                            u_dim = (u_m >= u_l) ? (u_m - u_l + 1) : (u_l - u_m + 1);
                        } catch (...) {}
                    } else {
                        try {
                            u_dim = eval_const_expr(u_msb.get());
                        } catch (...) {}
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member unpacked range");
                    unpacked_mult *= (uint32_t)u_dim;
                }
            }
            if (match(TokenType::TOKEN_REP_CONSEC)) {
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member associative array dimension");
                field_width = 64;
            }
            StructMemberNode sm;
            sm.name = mem_name;
            sm.width = field_width * unpacked_mult;
            sm.is_signed = mem_signed;
            sm.type_name = mem_type;
            if (mem_msb_expr) {
                sm.msb_expr = mem_msb_expr ? mem_msb_expr->clone() : nullptr;
                sm.lsb_expr = mem_lsb_expr ? mem_lsb_expr->clone() : nullptr;
            }
            sm.packed_dimensions = mem_packed_exprs;
            if (!member_packed_dims.empty()) {
                sm.msb = member_packed_dims[0].first;
                sm.lsb = member_packed_dims[0].second;
                if (member_packed_dims.size() > 1) {
                    int64_t outer_size = std::abs(member_packed_dims[0].first - member_packed_dims[0].second) + 1;
                    sm.elem_width = (outer_size > 0) ? (field_width / (uint32_t)outer_size) : 1;
                    sm.outer_low = std::min(member_packed_dims[0].first, member_packed_dims[0].second);
                } else {
                    sm.elem_width = 1;
                    sm.outer_low = std::min(member_packed_dims[0].first, member_packed_dims[0].second);
                }
            }
            if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                if (is_packed) {
                    throw std::runtime_error("Packed struct member declarations cannot have default values per IEEE 1800-2023 7.2.1");
                }
                sm.default_value = parse_expression();
            }
            struct_node->members.push_back(sm);
            if (!is_union) {
                struct_node->total_width += sm.width;
            }

            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after member declaration");
    }
    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing struct or union declaration");

    if (is_union) {
        uint32_t max_payload = 0;
        for (const auto& sm : struct_node->members) {
            if (sm.width > max_payload) max_payload = sm.width;
        }
        struct_node->payload_width = max_payload;
        if (is_tagged) {
            size_t N = struct_node->members.size();
            uint32_t tag_bits = 1;
            while ((1ULL << tag_bits) < N) {
                tag_bits++;
            }
            struct_node->tag_bits = tag_bits;
            struct_node->total_width = tag_bits + max_payload;
        } else {
            struct_node->total_width = max_payload;
        }
    }

    return struct_node;
}

std::unique_ptr<TypedefNode> Parser::parse_typedef() {
    expect(TokenType::TOKEN_TYPEDEF, "Expected 'typedef'");

    // Forward typedef struct: typedef struct <name>;
    if (current.type == TokenType::TOKEN_STRUCT && peek_token_n(1).type == TokenType::TOKEN_IDENTIFIER && peek_token_n(2).type == TokenType::TOKEN_SEMICOLON) {
        advance(); // consume 'struct'
        std::string s_name = current.text;
        advance(); // consume s_name
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';'");
        register_forward_type(s_name);
        return std::make_unique<TypedefNode>(s_name, true, false);
    }
    // Forward typedef union: typedef union <name>;
    if (current.type == TokenType::TOKEN_UNION && peek_token_n(1).type == TokenType::TOKEN_IDENTIFIER && peek_token_n(2).type == TokenType::TOKEN_SEMICOLON) {
        advance(); // consume 'union'
        std::string u_name = current.text;
        advance(); // consume u_name
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';'");
        register_forward_type(u_name);
        return std::make_unique<TypedefNode>(u_name, true, false);
    }
    // Forward typedef enum: typedef enum <name>;
    if (current.type == TokenType::TOKEN_ENUM && peek_token_n(1).type == TokenType::TOKEN_IDENTIFIER && peek_token_n(2).type == TokenType::TOKEN_SEMICOLON) {
        advance(); // consume 'enum'
        std::string e_name = current.text;
        advance(); // consume e_name
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';'");
        register_forward_type(e_name);
        return std::make_unique<TypedefNode>(e_name, true, false);
    }
    // Forward typedef: typedef <name>;
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token_n(1).type == TokenType::TOKEN_SEMICOLON) {
        std::string t_name = current.text;
        advance(); // consume t_name
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';'");
        register_forward_type(t_name);
        return std::make_unique<TypedefNode>(t_name, true, false);
    }

    if (current.type == TokenType::TOKEN_CLASS ||
        (current.type == TokenType::TOKEN_INTERFACE && peek_token().type == TokenType::TOKEN_CLASS)) {
        bool is_iface = false;
        if (current.type == TokenType::TOKEN_INTERFACE) {
            is_iface = true;
            advance(); // consume 'interface'
        }
        advance(); // consume 'class'
        std::string cls_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected class name after 'typedef class'");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after forward class declaration");

        if (current_parsing_package) {
            if (is_iface) current_parsing_package->forward_interface_classes.insert(cls_name);
            else current_parsing_package->forward_classes.insert(cls_name);
        } else if (current_parsing_module) {
            if (is_iface) current_parsing_module->forward_interface_classes.insert(cls_name);
            else current_parsing_module->forward_classes.insert(cls_name);
        } else {
            if (is_iface) global_forward_interface_classes.insert(cls_name);
            else global_forward_classes.insert(cls_name);
        }

        return std::make_unique<TypedefNode>(cls_name, true, is_iface);
    }

    if (current.type == TokenType::TOKEN_VIRTUAL) {
        advance(); // consume 'virtual'
        if (current.type == TokenType::TOKEN_INTERFACE) {
            advance(); // consume optional 'interface'
        }
        std::string base_iface = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected interface identifier after 'virtual'");
        while (match(TokenType::TOKEN_COLON_COLON)) {
            base_iface += "::" + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
        }
        if (match(TokenType::TOKEN_HASH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in virtual interface typedef");
            int pdepth = 1;
            while (pdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                advance();
            }
        }
        std::string mp_name = "";
        if (match(TokenType::TOKEN_DOT)) {
            mp_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected modport name after '.' in virtual interface typedef");
        }
        std::string tname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected typedef type identifier");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after typedef declaration");

        SimpleTypedef st;
        st.name = tname;
        st.base_type = base_iface;
        st.width = 64;
        st.is_signed = false;
        simple_typedef_map[tname] = st;
        global_simple_typedefs[tname] = 64;
        if (current_parsing_package) {
            current_parsing_package->simple_typedefs[tname] = st;
        } else if (current_parsing_module) {
            current_parsing_module->simple_typedefs[tname] = st;
        }
        resolved_typedefs.insert(tname);
        auto td = std::make_unique<TypedefNode>(tname, false, false);
        td->base_type = base_iface;
        td->width = 64;
        return td;
    }

    if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_INTEGER ||
        current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
        current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
        current.type == TokenType::TOKEN_REAL || current.type == TokenType::TOKEN_SHORTREAL ||
        current.type == TokenType::TOKEN_STRING || current.type == TokenType::TOKEN_CHANDLE ||
        current.type == TokenType::TOKEN_VOID ||
        current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED) {
        if (current.type != TokenType::TOKEN_STRUCT && current.type != TokenType::TOKEN_ENUM) {
            std::string base_t = current.text;
            advance();
            while (current.type == TokenType::TOKEN_COLON_COLON || current.type == TokenType::TOKEN_HASH || current.type == TokenType::TOKEN_DOT) {
                if (match(TokenType::TOKEN_HASH)) {
                    base_t += "#";
                    if (match(TokenType::TOKEN_LPAREN)) {
                        base_t += "(";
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
                            base_t += current.text;
                            advance();
                        }
                        base_t += ")";
                    }
                } else if (match(TokenType::TOKEN_COLON_COLON)) {
                    base_t += "::" + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in typedef");
                } else if (match(TokenType::TOKEN_DOT)) {
                    base_t += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in typedef");
                }
            }
            bool is_sgn = (base_t == "integer" || base_t == "int" || base_t == "byte" || base_t == "shortint" || base_t == "longint" || base_t == "signed");
            if (match(TokenType::TOKEN_SIGNED)) {
                is_sgn = true;
            } else if (match(TokenType::TOKEN_UNSIGNED)) {
                is_sgn = false;
            }
            uint32_t width = 1;
            if (base_t == "integer" || base_t == "int") width = 32;
            else if (base_t == "byte") width = 8;
            else if (base_t == "shortint") width = 16;
            else if (base_t == "longint" || base_t == "time") width = 64;
            else if (base_t == "real") width = 64;
            else if (base_t == "shortreal") width = 32;
            else if (base_t == "string") width = 64;

            auto struct_def = get_struct_typedef(base_t);
            auto enum_def = get_enum_typedef(base_t);
            SimpleTypedef sm_def;
            bool has_sm = get_simple_typedef(base_t, sm_def);
            if (base_t.find('.') != std::string::npos) {
                size_t dot = base_t.find('.');
                std::string obj_n = base_t.substr(0, dot);
                std::string typ_n = base_t.substr(dot + 1);
                std::string iface_type = "";
                if (current_parsing_module) {
                    for (const auto& inst : current_parsing_module->instantiations) {
                        if (inst->instance_name == obj_n) { iface_type = inst->module_type; break; }
                    }
                    if (iface_type.empty()) {
                        for (const auto& p : current_parsing_module->ports) {
                            if (p.name == obj_n && !p.interface_name.empty()) { iface_type = p.interface_name; break; }
                        }
                    }
                }
                if (!struct_def) struct_def = get_struct_typedef(typ_n);
                if (!struct_def && !iface_type.empty()) struct_def = get_struct_typedef(iface_type + "::" + typ_n);
                if (!enum_def) enum_def = get_enum_typedef(typ_n);
                if (!enum_def && !iface_type.empty()) enum_def = get_enum_typedef(iface_type + "::" + typ_n);
                if (!has_sm) has_sm = get_simple_typedef(typ_n, sm_def);
                if (!has_sm && !iface_type.empty()) has_sm = get_simple_typedef(iface_type + "::" + typ_n, sm_def);
            }
            bool is_builtin = (base_t == "logic" || base_t == "bit" || base_t == "reg" || base_t == "wire" ||
                               base_t == "tri" || base_t == "wand" || base_t == "wor" ||
                               base_t == "integer" || base_t == "int" || base_t == "byte" ||
                               base_t == "shortint" || base_t == "longint" || base_t == "time" ||
                               base_t == "string" || base_t == "chandle" || base_t == "real" ||
                               base_t == "shortreal" || base_t == "void" || base_t == "signed" ||
                               base_t == "unsigned");
            bool is_type_param = false;
            if (current_parsing_class) {
                for (const auto& p : current_parsing_class->parameters) {
                    if (p.name == base_t) { is_type_param = true; break; }
                }
            }
            if (!is_type_param && current_parsing_module) {
                for (const auto& p : current_parsing_module->parameters) {
                    if (p.name == base_t) { is_type_param = true; break; }
                }
            }
            bool is_scoped_or_param = (base_t.find("::") != std::string::npos) || (base_t.find('#') != std::string::npos) || (base_t.find('.') != std::string::npos);
            if (!is_builtin && !struct_def && !enum_def && !has_sm && !is_class(base_t) && !is_forward_class(base_t) && !is_type_param && !is_scoped_or_param) {
                throw std::runtime_error("Defining a type using undefined type '" + base_t + "' per IEEE 1800-2023 6.18");
            }
            if (struct_def) {
                width = struct_def->total_width;
                is_sgn = struct_def->is_signed;
            } else if (enum_def) {
                width = enum_def->base_width;
                is_sgn = enum_def->is_signed;
            } else if (has_sm) {
                width = sm_def.width;
                is_sgn = sm_def.is_signed;
            }

            auto eval_dim_expr = [&](ExpressionNode* e) -> int64_t {
                if (!e) return 0;
                try {
                    const auto& pmap = current_parsing_package ? current_parsing_package->param_constants : std::unordered_map<std::string, uint64_t>{};
                    return (int64_t)eval_const_expr_with_params(e, pmap);
                } catch (...) {}
                if (auto num = dynamic_cast<NumberNode*>(e)) {
                    return (int64_t)num->aval;
                }
                return 0;
            };

            std::vector<AstDimension> packed_dims;
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto msb_e = parse_expression();
                std::unique_ptr<ExpressionNode> lsb_e = nullptr;
                if (match(TokenType::TOKEN_COLON)) {
                    lsb_e = parse_expression();
                } else {
                    lsb_e = std::make_unique<NumberNode>(0, 32);
                    msb_e = std::make_unique<BinaryOpNode>("-", std::move(msb_e), std::make_unique<NumberNode>(1, 32));
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in typedef range");
                int64_t msb_v = eval_dim_expr(msb_e.get());
                int64_t lsb_v = eval_dim_expr(lsb_e.get());
                uint32_t dim_w = (msb_v >= lsb_v) ? (uint32_t)(msb_v - lsb_v + 1) : (uint32_t)(lsb_v - msb_v + 1);
                if (dim_w == 0) dim_w = 1;
                width *= dim_w;
                AstDimension ad;
                ad.left_expr = std::move(msb_e);
                ad.right_expr = std::move(lsb_e);
                ad.is_single = false;
                packed_dims.push_back(std::move(ad));
            }
            if (packed_dims.empty()) {
                const auto* base_meta = find_type_dim_metadata(base_t);
                if (base_meta) {
                    uint32_t bw = 1;
                    for (const auto& d : base_meta->dimensions) {
                        if (!d.is_unpacked) bw *= (uint32_t)d.size();
                    }
                    if (bw > 1) width = bw;
                }
            }
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                std::string tname = current.text;
                advance();
                std::vector<AstDimension> unpacked_dims;
                bool is_unpacked_arr = false;
                bool is_dynamic_arr = false;
                uint32_t total_elements = 1;
                int64_t arr_start = 0;
                int64_t arr_end = 0;
                while (match(TokenType::TOKEN_LBRACKET) || match(TokenType::TOKEN_REP_CONSEC)) {
                    is_unpacked_arr = true;
                    if (current.type == TokenType::TOKEN_RBRACKET) {
                        advance();
                        is_dynamic_arr = true;
                        total_elements = 0;
                        continue;
                    }
                    if (match(TokenType::TOKEN_STAR)) {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                        is_dynamic_arr = true;
                        total_elements = 0;
                        continue;
                    }
                    if (match(TokenType::TOKEN_RBRACKET)) {
                        is_dynamic_arr = true;
                        total_elements = 0;
                        break;
                    }
                    // Associative array indexed by data type: e.g. [bit], [bit[31:0]], [string]
                    if (current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_LOGIC ||
                        current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_REG ||
                        current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_STRING ||
                        (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "string" || is_type_identifier(current.text)))) {
                        advance();
                        while (match(TokenType::TOKEN_LBRACKET)) {
                            while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                            match(TokenType::TOKEN_RBRACKET);
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                        is_dynamic_arr = true;
                        total_elements = 0;
                        continue;
                    }
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in typedef dimension");
                    int64_t b1 = eval_dim_expr(l.get());
                    int64_t b2 = r ? eval_dim_expr(r.get()) : 0;
                    if (is_single) {
                        arr_start = 0;
                        arr_end = b1 > 0 ? (b1 - 1) : 0;
                        total_elements *= (b1 > 0 ? (uint32_t)b1 : 1);
                    } else {
                        arr_start = b1;
                        arr_end = b2;
                        int64_t cnt = (b2 >= b1) ? (b2 - b1 + 1) : (b1 - b2 + 1);
                        total_elements *= (cnt > 0 ? (uint32_t)cnt : 1);
                    }
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    unpacked_dims.push_back(std::move(ad));
                }
                match(TokenType::TOKEN_SEMICOLON);
                if (is_forward_class(tname)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + tname + "' was declared as 'typedef class' but subsequently defined as a non-class type per IEEE 1800-2023 §6.18");
                }
                auto td = std::make_unique<TypedefNode>(tname, false, false);
                td->base_type = base_t;
                td->width = width;
                td->is_signed = is_sgn;
                td->packed_dims = packed_dims;

                if (is_dynamic_arr) {
                    td->is_unpacked_array = true;
                    td->is_dynamic_array = true;
                    td->elem_type = base_t;
                    td->elem_width = width;
                    td->elem_signed = is_sgn;
                    td->array_size = 0;

                    VariableDimMetadata vdm;
                    vdm.name = tname;
                    vdm.unpacked_dims = 1;
                    vdm.is_vector_or_array = true;
                    vdm.is_dynamic = true;
                    ArrayDimInfo dinfo;
                    dinfo.left = 0;
                    dinfo.right = -1;
                    dinfo.is_unpacked = true;
                    dinfo.is_dynamic = true;
                    vdm.dimensions.push_back(dinfo);

                    global_type_dimensions[tname] = vdm;
                    if (current_parsing_package) {
                        global_type_dimensions[current_parsing_package->name + "::" + tname] = vdm;
                        current_parsing_package->type_dimensions[tname] = vdm;
                    } else if (current_parsing_module) {
                        current_parsing_module->type_dimensions[tname] = vdm;
                    }

                    UnpackedArrayTypedef uinfo{tname, base_t, width, is_sgn, 0, 0, 0, true};
                    unpacked_array_typedef_map[tname] = uinfo;
                    global_unpacked_array_typedefs[tname] = uinfo;
                    if (current_parsing_package) {
                        current_parsing_package->unpacked_array_typedefs[tname] = uinfo;
                    } else if (current_parsing_module) {
                        current_parsing_module->unpacked_array_typedefs[tname] = uinfo;
                    }
                    return td;
                }

                VariableDimMetadata vdm;
                vdm.name = tname;
                for (const auto& udim : unpacked_dims) {
                    int64_t b1 = eval_dim_expr(udim.left_expr.get());
                    int64_t b2 = udim.right_expr ? eval_dim_expr(udim.right_expr.get()) : 0;
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    vdm.dimensions.push_back(info);
                }
                vdm.unpacked_dims = (uint32_t)unpacked_dims.size();

                if (!packed_dims.empty()) {
                    for (const auto& pdim : packed_dims) {
                        int64_t b1 = eval_dim_expr(pdim.left_expr.get());
                        int64_t b2 = pdim.right_expr ? eval_dim_expr(pdim.right_expr.get()) : 0;
                        ArrayDimInfo info;
                        info.left = b1;
                        info.right = b2;
                        info.is_unpacked = false;
                        vdm.dimensions.push_back(info);
                    }
                    const VariableDimMetadata* base_vdm = find_type_dim_metadata(base_t);
                    if (base_vdm) {
                        for (const auto& d : base_vdm->dimensions) {
                            if (!d.is_unpacked) {
                                vdm.dimensions.push_back(d);
                            }
                        }
                    } else if (struct_def && struct_def->is_packed && struct_def->total_width > 0) {
                        vdm.dimensions.push_back(ArrayDimInfo{(int64_t)struct_def->total_width - 1, 0, false});
                    } else if (base_t == "int" || base_t == "integer") {
                        vdm.dimensions.push_back(ArrayDimInfo{31, 0, false});
                    } else if (base_t == "byte") {
                        vdm.dimensions.push_back(ArrayDimInfo{7, 0, false});
                    } else if (base_t == "shortint") {
                        vdm.dimensions.push_back(ArrayDimInfo{15, 0, false});
                    } else if (base_t == "longint") {
                        vdm.dimensions.push_back(ArrayDimInfo{63, 0, false});
                    }
                } else {
                    const VariableDimMetadata* base_vdm = find_type_dim_metadata(base_t);
                    if (base_vdm) {
                        for (const auto& d : base_vdm->dimensions) {
                            if (!d.is_unpacked) {
                                vdm.dimensions.push_back(d);
                            }
                        }
                    } else if (base_t == "int" || base_t == "integer") {
                        vdm.dimensions.push_back(ArrayDimInfo{31, 0, false});
                    } else if (base_t == "byte") {
                        vdm.dimensions.push_back(ArrayDimInfo{7, 0, false});
                    } else if (base_t == "shortint") {
                        vdm.dimensions.push_back(ArrayDimInfo{15, 0, false});
                    } else if (base_t == "longint") {
                        vdm.dimensions.push_back(ArrayDimInfo{63, 0, false});
                    }
                }
                if (!vdm.dimensions.empty()) {
                    vdm.is_vector_or_array = true;
                }

                global_type_dimensions[tname] = vdm;
                if (current_parsing_package) {
                    global_type_dimensions[current_parsing_package->name + "::" + tname] = vdm;
                    current_parsing_package->type_dimensions[tname] = vdm;
                } else if (current_parsing_module) {
                    current_parsing_module->type_dimensions[tname] = vdm;
                }
                if (is_unpacked_arr) {
                    td->is_unpacked_array = true;
                    td->elem_type = base_t;
                    td->elem_width = width;
                    td->elem_signed = is_sgn;
                    td->array_size = total_elements;
                    td->arr_start_idx = arr_start;
                    td->arr_end_idx = arr_end;
                    td->unpacked_dims = std::move(unpacked_dims);

                    UnpackedArrayTypedef uinfo{tname, base_t, width, is_sgn, total_elements, arr_start, arr_end};
                    unpacked_array_typedef_map[tname] = uinfo;
                    global_unpacked_array_typedefs[tname] = uinfo;
                    if (current_parsing_package) {
                        current_parsing_package->unpacked_array_typedefs[tname] = uinfo;
                    } else if (current_parsing_module) {
                        current_parsing_module->unpacked_array_typedefs[tname] = uinfo;
                    }
                } else {
                    simple_typedef_map[tname] = {tname, base_t, width, is_sgn};
                    if (current_parsing_package) {
                        current_parsing_package->simple_typedefs[tname] = {tname, base_t, width, is_sgn};
                    } else if (current_parsing_module) {
                        current_parsing_module->simple_typedefs[tname] = {tname, base_t, width, is_sgn};
                    }
                    if (packed_dims.empty()) {
                        if (struct_def) {
                            struct_typedef_map[tname] = struct_def;
                            if (current_parsing_package) current_parsing_package->struct_typedefs[tname] = struct_def;
                            else if (current_parsing_module) current_parsing_module->struct_typedefs[tname] = struct_def;
                        }
                        if (enum_def) {
                            typedef_map[tname] = enum_def;
                            if (current_parsing_package) current_parsing_package->enum_typedefs[tname] = enum_def;
                            else if (current_parsing_module) current_parsing_module->enum_typedefs[tname] = enum_def;
                        }
                    }
                    resolved_typedefs.insert(tname);
                }
                return td;
            }
        }
    }

    if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
        auto struct_node = parse_struct_or_union_body();
        std::string type_name = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected typedef type identifier");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after typedef declaration");
        resolved_typedefs.insert(type_name);

        if (is_forward_class(type_name)) {
            throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + type_name + "' was declared as 'typedef class' but subsequently defined as a non-class type per IEEE 1800-2023 §6.18");
        }

        struct_typedef_map[type_name] = struct_node;
        if (current_parsing_package) {
            current_parsing_package->struct_typedefs[type_name] = struct_node;
        } else if (current_parsing_module) {
            current_parsing_module->struct_typedefs[type_name] = struct_node;
        }
        if (struct_node->is_packed && struct_node->total_width > 0) {
            VariableDimMetadata svdm;
            svdm.name = type_name;
            svdm.dimensions.push_back(ArrayDimInfo{(int64_t)struct_node->total_width - 1, 0, false});
            svdm.unpacked_dims = 0;
            svdm.is_vector_or_array = true;
            global_type_dimensions[type_name] = svdm;
            if (current_parsing_package) {
                global_type_dimensions[current_parsing_package->name + "::" + type_name] = svdm;
                current_parsing_package->type_dimensions[type_name] = svdm;
            } else if (current_parsing_module) {
                current_parsing_module->type_dimensions[type_name] = svdm;
            }
        }
        return std::make_unique<TypedefNode>(type_name, struct_node);
    }

    expect(TokenType::TOKEN_ENUM, "Expected 'enum' or 'struct' in typedef");

    uint32_t width = 32;
    bool is_signed = true;
    std::string base_type_name = "int";

    // Optional base type
    if (current.type == TokenType::TOKEN_IDENTIFIER && (is_typedef(current.text) || is_simple_typedef(current.text) || find_type_dim_metadata(current.text) != nullptr)) {
        base_type_name = current.text;
        advance();
        while (match(TokenType::TOKEN_COLON_COLON)) {
            base_type_name += "::" + current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::' in enum base type");
        }
        SimpleTypedef sm_def;
        if (get_simple_typedef(base_type_name, sm_def)) {
            width = sm_def.width;
            is_signed = sm_def.is_signed;
        } else if (auto st = get_struct_typedef(base_type_name)) {
            width = st->total_width;
            is_signed = st->is_signed;
        } else if (auto et = get_enum_typedef(base_type_name)) {
            width = et->base_width;
            is_signed = et->is_signed;
        } else if (const auto* vdm = find_type_dim_metadata(base_type_name)) {
            uint32_t bw = 1;
            for (const auto& d : vdm->dimensions) {
                if (!d.is_unpacked) bw *= (uint32_t)d.size();
            }
            if (bw > 1) width = bw;
            is_signed = false;
        }
    } else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG ||
        current.type == TokenType::TOKEN_WIRE  || current.type == TokenType::TOKEN_INTEGER ||
        current.type == TokenType::TOKEN_BIT   || current.type == TokenType::TOKEN_SIGNED ||
        current.type == TokenType::TOKEN_UNSIGNED ||
        (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "bit" || current.text == "signed" || current.text == "unsigned"))) {

        if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
            is_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
            is_signed = false;
            advance();
        } else {
            is_signed = false;
        }

        if (current.type == TokenType::TOKEN_INTEGER) {
            width = 32;
            is_signed = true;
            base_type_name = "integer";
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int") {
            width = 32;
            is_signed = true;
            base_type_name = "int";
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "byte") {
            width = 8;
            is_signed = true;
            base_type_name = "byte";
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortint") {
            width = 16;
            is_signed = true;
            base_type_name = "shortint";
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "longint") {
            width = 64;
            is_signed = true;
            base_type_name = "longint";
            advance();
        } else if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_REG) {
            base_type_name = current.text;
            width = 1;
            advance();
        }

        if (current.type == TokenType::TOKEN_SIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "signed")) {
            is_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_UNSIGNED || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "unsigned")) {
            is_signed = false;
            advance();
        }

        if (match(TokenType::TOKEN_LBRACKET)) {
            auto msb_e = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in base type range");
            auto lsb_e = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in base type range");
            try {
                int64_t m = (int64_t)eval_const_expr(msb_e.get());
                int64_t l = (int64_t)eval_const_expr(lsb_e.get());
                width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
            } catch (...) {}
        }
    } else if (match(TokenType::TOKEN_LBRACKET)) {
        auto msb_e = parse_expression();
        expect(TokenType::TOKEN_COLON, "Expected ':' in base type range");
        auto lsb_e = parse_expression();
        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in base type range");
        try {
            int64_t m = (int64_t)eval_const_expr(msb_e.get());
            int64_t l = (int64_t)eval_const_expr(lsb_e.get());
            width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
        } catch (...) {}
        is_signed = false;
        base_type_name = "logic";
    }

    expect(TokenType::TOKEN_LBRACE, "Expected '{' in enum declaration");
    auto enum_node = std::make_shared<EnumTypeNode>();
    enum_node->base_width = width;
    enum_node->is_signed = is_signed;
    enum_node->base_type_name = base_type_name;

    uint64_t current_val = 0;
    uint64_t current_bval = 0;
    bool prev_had_xz = false;
    while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
        std::string mname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected enum member identifier");

        bool curr_had_xz = false;
        if (match(TokenType::TOKEN_EQUAL)) {
            auto val_expr = parse_expression();
            if (auto num = dynamic_cast<NumberNode*>(val_expr.get())) {
                current_val = num->aval;
                current_bval = num->bval;
                if (num->explicit_size && num->width != width) {
                    throw std::runtime_error("If integer value expression is a sized literal constant, it shall be an error if the size is different from the enum base type per IEEE 1800-2023 6.19");
                }
                if (num->bval != 0) {
                    curr_had_xz = true;
                    if (base_type_name == "bit" || base_type_name == "byte" || base_type_name == "int" || base_type_name == "shortint" || base_type_name == "longint") {
                        throw std::runtime_error("An enumerated name with x or z assignments assigned to an enum with 2-state declaration shall be a syntax error per IEEE 1800-2023 6.19");
                    }
                }
            } else {
                if (expr_has_xz(val_expr.get())) {
                    curr_had_xz = true;
                    if (base_type_name == "bit" || base_type_name == "byte" || base_type_name == "int" || base_type_name == "shortint" || base_type_name == "longint") {
                        throw std::runtime_error("An enumerated name with x or z assignments assigned to an enum with 2-state declaration shall be a syntax error per IEEE 1800-2023 6.19");
                    }
                }
                try {
                    current_val = eval_const_expr(val_expr.get());
                    current_bval = 0;
                } catch (...) {}
            }
        } else {
            current_bval = 0;
            if (prev_had_xz) {
                throw std::runtime_error("An unassigned enumerated name that follows an enum name with x or z assignments shall be a syntax error per IEEE 1800-2023 6.19");
            }
        }
        prev_had_xz = curr_had_xz;

        LogicVal mval(width, current_val, current_bval);
        enum_node->members.push_back({mname, mval});
        current_val++;
        current_bval = 0;

        if (match(TokenType::TOKEN_COMMA)) continue;
        break;
    }
    expect(TokenType::TOKEN_RBRACE, "Expected '}' closing enum member list");

    std::string type_name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected typedef type identifier");
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after typedef declaration");
    resolved_typedefs.insert(type_name);

    if (is_forward_class(type_name)) {
        throw std::runtime_error("[CAS-DTINPCIL] Identifier '" + type_name + "' was declared as 'typedef class' but subsequently defined as a non-class type per IEEE 1800-2023 §6.18");
    }

    typedef_map[type_name] = enum_node;
    if (current_parsing_package) {
        current_parsing_package->enum_typedefs[type_name] = enum_node;
        for (const auto& m : enum_node->members) {
            current_parsing_package->enum_constant_map[m.first] = m.second;
        }
    } else if (current_parsing_module) {
        current_parsing_module->enum_typedefs[type_name] = enum_node;
    }

    VariableDimMetadata edim;
    edim.name = type_name;
    edim.dimensions.push_back({(int64_t)width - 1, 0, false, false, false});
    edim.is_vector_or_array = true;
    edim.unpacked_dims = 0;
    global_type_dimensions[type_name] = edim;
    if (current_parsing_package) {
        current_parsing_package->type_dimensions[type_name] = edim;
        global_type_dimensions[current_parsing_package->name + "::" + type_name] = edim;
    }
    return std::make_unique<TypedefNode>(type_name, enum_node);
}

uint64_t Parser::eval_const_expr_with_params(ExpressionNode* expr, const std::unordered_map<std::string, uint64_t>& params) {
    if (!expr) return 0;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        return num->aval;
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        auto it = params.find(id->name);
        if (it != params.end()) return it->second;
        if (current_parsing_module) {
            for (const auto& p : current_parsing_module->parameters) {
                if (p.name == id->name && p.default_expr && p.default_expr.get() != expr) {
                    try {
                        uint64_t v = eval_const_expr_with_params(p.default_expr.get(), params);
                        if (v != 0) return v;
                    } catch (...) {}
                }
            }
            auto eit = current_parsing_module->explicit_imports.find(id->name);
            if (eit != current_parsing_module->explicit_imports.end()) {
                auto pit = global_packages.find(eit->second.first);
                if (pit != global_packages.end()) {
                    auto cit = pit->second->param_constants.find(eit->second.second);
                    if (cit != pit->second->param_constants.end()) return cit->second;
                }
            }
            for (const auto& pkg_name : current_parsing_module->wildcard_imports) {
                auto pit = global_packages.find(pkg_name);
                if (pit != global_packages.end()) {
                    auto cit = pit->second->param_constants.find(id->name);
                    if (cit != pit->second->param_constants.end()) return cit->second;
                }
            }
        }
        if (current_parsing_package) {
            auto it_ec = current_parsing_package->enum_constant_map.find(id->name);
            if (it_ec != current_parsing_package->enum_constant_map.end()) return it_ec->second.aval;
        }
        auto colon = id->name.find("::");
        if (colon != std::string::npos) {
            std::string pkg = id->name.substr(0, colon);
            std::string item = id->name.substr(colon + 2);
            auto pit = global_packages.find(pkg);
            if (pit != global_packages.end()) {
                auto cit = pit->second->param_constants.find(item);
                if (cit != pit->second->param_constants.end()) return cit->second;
                auto ecit = pit->second->enum_constant_map.find(item);
                if (ecit != pit->second->enum_constant_map.end()) return ecit->second.aval;
            }
        }
        for (const auto& kv : global_packages) {
            auto cit = kv.second->param_constants.find(id->name);
            if (cit != kv.second->param_constants.end()) return cit->second;
            auto ecit = kv.second->enum_constant_map.find(id->name);
            if (ecit != kv.second->enum_constant_map.end()) return ecit->second.aval;
        }
        return 0;
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        auto it = params.find(ma->var_name + "." + ma->member_name);
        if (it != params.end()) return it->second;
        auto it2 = params.find(ma->member_name);
        if (it2 != params.end()) return it2->second;

        auto it_def = Lexer::global_defines.find("RV_" + ma->member_name);
        if (it_def != Lexer::global_defines.end()) {
            std::string s = it_def->second;
            auto hpos = s.find("'h");
            if (hpos == std::string::npos) hpos = s.find("'H");
            if (hpos != std::string::npos) {
                try { return std::stoull(s.substr(hpos + 2), nullptr, 16); } catch (...) {}
            }
            auto bpos = s.find("'b");
            if (bpos == std::string::npos) bpos = s.find("'B");
            if (bpos != std::string::npos) {
                try { return std::stoull(s.substr(bpos + 2), nullptr, 2); } catch (...) {}
            }
            try { return std::stoull(s, nullptr, 0); } catch (...) {}
        }

        for (const auto& kv : global_packages) {
            auto cit = kv.second->param_constants.find(ma->member_name);
            if (cit != kv.second->param_constants.end()) return cit->second;
        }

        if (current_parsing_module) {
            for (const auto& p : current_parsing_module->parameters) {
                if (p.name == ma->member_name && p.default_expr) {
                    try {
                        uint64_t v = eval_const_expr_with_params(p.default_expr.get(), params);
                        if (v != 0) return v;
                    } catch (...) {}
                }
            }
        }
        if (current_parsing_package) {
            auto it4 = current_parsing_package->param_constants.find(ma->member_name);
            if (it4 != current_parsing_package->param_constants.end()) return it4->second;
        }
        return 0;
    }
    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        auto pit = global_packages.find(sma->class_type_name);
        if (pit != global_packages.end()) {
            auto cit = pit->second->param_constants.find(sma->member_name);
            if (cit != pit->second->param_constants.end()) return cit->second;
        }
        return 0;
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        uint64_t val = eval_const_expr_with_params(un->operand.get(), params);
        if (un->op == "-" || un->op == "NEG") return -val;
        if (un->op == "~") return ~val;
        if (un->op == "!") return !val;
        return val;
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        uint64_t l = eval_const_expr_with_params(bin->lhs.get(), params);
        uint64_t r = eval_const_expr_with_params(bin->rhs.get(), params);
        if (bin->op == "+") return l + r;
        if (bin->op == "-") return l - r;
        if (bin->op == "*") return l * r;
        if (bin->op == "**") {
            uint64_t base = l;
            uint64_t exp = r;
            uint64_t res = 1;
            while (exp > 0) {
                if (exp & 1) res *= base;
                base *= base;
                exp >>= 1;
            }
            return res;
        }
        if (bin->op == "/") return r != 0 ? (l / r) : 0;
        if (bin->op == "%") return r != 0 ? (l % r) : 0;
        if (bin->op == "<<" || bin->op == "<<<") return l << r;
        if (bin->op == ">>" || bin->op == ">>>") return l >> r;
        if (bin->op == "&") return l & r;
        if (bin->op == "|") return l | r;
        if (bin->op == "^") return l ^ r;
        if (bin->op == "==" || bin->op == "===") return l == r;
        if (bin->op == "!=" || bin->op == "!==") return l != r;
        if (bin->op == "<") return l < r;
        if (bin->op == "<=") return l <= r;
        if (bin->op == ">") return l > r;
        if (bin->op == ">=") return l >= r;
        return l;
    }
    if (auto to = dynamic_cast<TernaryOpNode*>(expr)) {
        uint64_t cond = eval_const_expr_with_params(to->condition.get(), params);
        if (cond) return eval_const_expr_with_params(to->true_expr.get(), params);
        else return eval_const_expr_with_params(to->false_expr.get(), params);
    }
    if (auto clog = dynamic_cast<Clog2Node*>(expr)) {
        uint64_t v = eval_const_expr_with_params(clog->operand.get(), params);
        return compute_clog2(v);
    }
    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        if (smc->method_name == "vbits") {
            if (!smc->args.empty()) {
                uint64_t val = eval_const_expr_with_params(smc->args[0].get(), params);
                return (val == 1) ? 1 : compute_clog2(val);
            }
        }
        if (smc->method_name == "ceil_div") {
            if (smc->args.size() >= 2) {
                uint64_t dividend = eval_const_expr_with_params(smc->args[0].get(), params);
                uint64_t divisor = eval_const_expr_with_params(smc->args[1].get(), params);
                return (divisor != 0) ? (dividend + divisor - 1) / divisor : 0;
            }
        }
    }
    if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
        std::string fname = fc->func_name;
        auto colon = fname.rfind("::");
        if (colon != std::string::npos) fname = fname.substr(colon + 2);
        if (fname == "vbits") {
            if (!fc->args.empty()) {
                uint64_t val = eval_const_expr_with_params(fc->args[0].get(), params);
                return (val == 1) ? 1 : compute_clog2(val);
            }
        }
        if (fname == "ceil_div") {
            if (fc->args.size() >= 2) {
                uint64_t dividend = eval_const_expr_with_params(fc->args[0].get(), params);
                uint64_t divisor = eval_const_expr_with_params(fc->args[1].get(), params);
                return (divisor != 0) ? (dividend + divisor - 1) / divisor : 0;
            }
        }
    }
    if (auto cbn = dynamic_cast<CountBitsNode*>(expr)) {
        uint64_t tval = eval_const_expr_with_params(cbn->target_expr.get(), params);
        uint32_t w = 32;
        if (auto num = dynamic_cast<NumberNode*>(cbn->target_expr.get())) {
            w = num->width;
        }
        bool match_0 = false;
        bool match_1 = false;
        for (auto& c : cbn->control_bits) {
            uint64_t cv = eval_const_expr_with_params(c.get(), params);
            if ((cv & 1ULL) == 0) match_0 = true;
            else match_1 = true;
        }
        uint32_t count = 0;
        uint32_t limit = std::min(w, 64U);
        for (uint32_t i = 0; i < limit; ++i) {
            bool bit = (tval >> i) & 1ULL;
            if (!bit && match_0) count++;
            else if (bit && match_1) count++;
        }
        return (uint64_t)count;
    }
    if (auto adqn = dynamic_cast<ArrayDimensionQueryNode*>(expr)) {
        std::string var_name = adqn->type_name_arg;
        if (var_name.empty() && adqn->target) {
            if (auto id = dynamic_cast<IdentifierNode*>(adqn->target.get())) {
                var_name = id->name;
            }
        }
        const VariableDimMetadata* tmeta = find_type_dim_metadata(var_name);
        if (tmeta && !tmeta->dimensions.empty()) {
            if (adqn->kind == DimQueryKind::TOTAL_DIMENSIONS) return (uint64_t)tmeta->dimensions.size();
            else return (uint64_t)tmeta->unpacked_dims;
        }
        throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
    }
    if (auto abqn = dynamic_cast<ArrayBoundQueryNode*>(expr)) {
        std::string var_name = abqn->type_name_arg;
        if (var_name.empty()) {
            if (auto id = dynamic_cast<IdentifierNode*>(abqn->target.get())) {
                var_name = id->name;
            }
        }
        const VariableDimMetadata* tmeta = find_type_dim_metadata(var_name);
        if (!tmeta || tmeta->dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
        }
        int64_t dim = 1;
        if (abqn->dimension_expr) {
            dim = (int64_t)eval_const_expr_with_params(abqn->dimension_expr.get(), params);
        }
        if (dim < 1 || (size_t)dim > tmeta->dimensions.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 20.7");
        }
        const auto& d = tmeta->dimensions[dim - 1];
        switch (abqn->kind) {
            case BoundQueryKind::LEFT: return (uint64_t)(int64_t)d.left;
            case BoundQueryKind::RIGHT: return (uint64_t)(int64_t)d.right;
            case BoundQueryKind::LOW: return (uint64_t)(int64_t)d.low();
            case BoundQueryKind::HIGH: return (uint64_t)(int64_t)d.high();
            case BoundQueryKind::INCREMENT: {
                int64_t inc = d.increment();
                return (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
            }
        }
    }
    if (auto aqn = dynamic_cast<ArrayQueryNode*>(expr)) {
        std::string var_name = "";
        if (auto id = dynamic_cast<IdentifierNode*>(aqn->array_expr.get())) {
            var_name = id->name;
        }
        const VariableDimMetadata* tmeta = find_type_dim_metadata(var_name);
        if (tmeta && !tmeta->dimensions.empty()) {
            if (aqn->query_type == ArrayQueryType::DIMENSIONS) return (uint64_t)tmeta->dimensions.size();
            if (aqn->query_type == ArrayQueryType::UNPACKED_DIMENSIONS) return (uint64_t)tmeta->unpacked_dims;
            int64_t dim = 1;
            if (aqn->dim_expr) {
                dim = (int64_t)eval_const_expr_with_params(aqn->dim_expr.get(), params);
            }
            if (dim >= 1 && (size_t)dim <= tmeta->dimensions.size()) {
                const auto& d = tmeta->dimensions[dim - 1];
                switch (aqn->query_type) {
                    case ArrayQueryType::SIZE: return (uint64_t)d.size();
                    case ArrayQueryType::LEFT: return (uint64_t)(int64_t)d.left;
                    case ArrayQueryType::RIGHT: return (uint64_t)(int64_t)d.right;
                    case ArrayQueryType::LOW: return (uint64_t)(int64_t)d.low();
                    case ArrayQueryType::HIGH: return (uint64_t)(int64_t)d.high();
                    case ArrayQueryType::INCREMENT: {
                        int64_t inc = d.increment();
                        return (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
                    }
                    default: break;
                }
            }
        }
    }
    if (auto pm = dynamic_cast<PatternMemberNode*>(expr)) {
        return eval_const_expr_with_params(pm->value.get(), params);
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        uint64_t res = 0;
        for (auto& elem : cat->elements) {
            uint64_t val = eval_const_expr_with_params(elem.get(), params);
            uint32_t w = 1;
            if (auto num = dynamic_cast<NumberNode*>(elem.get())) {
                w = num->width;
            }
            res = (res << w) | (val & ((w >= 64) ? ~0ULL : ((1ULL << w) - 1)));
        }
        return res;
    }
    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        std::vector<std::string> named_members;
        for (const auto& elem : ucat->elements) {
            if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                if (!pm->member_name.empty() && pm->member_name != "default") {
                    named_members.push_back(pm->member_name);
                }
            }
        }

        const StructTypeNode* st = nullptr;
        if (!named_members.empty()) {
            auto matches = [&](const StructTypeNode* s) -> bool {
                if (!s) return false;
                for (const auto& nm : named_members) {
                    bool found = false;
                    for (const auto& m : s->members) {
                        if (m.name == nm) { found = true; break; }
                    }
                    if (!found) return false;
                }
                return true;
            };

            if (current_parsing_package) {
                for (const auto& pair : current_parsing_package->struct_typedefs) {
                    if (matches(pair.second.get())) { st = pair.second.get(); break; }
                }
            }
            if (!st && current_parsing_module) {
                for (const auto& pair : current_parsing_module->struct_typedefs) {
                    if (matches(pair.second.get())) { st = pair.second.get(); break; }
                }
            }
            if (!st) {
                for (const auto& kv : global_packages) {
                    for (const auto& pair : kv.second->struct_typedefs) {
                        if (matches(pair.second.get())) { st = pair.second.get(); break; }
                    }
                    if (st) break;
                }
            }
        }

        if (st) {
            size_t n = st->members.size();
            std::vector<uint32_t> offsets(n, 0);
            uint32_t running_offset = 0;
            for (int i = (int)n - 1; i >= 0; --i) {
                offsets[i] = running_offset;
                running_offset += st->members[i].width;
            }
            uint64_t total = 0;
            size_t pos_idx = 0;
            for (const auto& elem : ucat->elements) {
                if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                    if (pm->member_name == "default") continue;
                    if (!pm->member_name.empty()) {
                        for (size_t i = 0; i < n; ++i) {
                            if (st->members[i].name == pm->member_name) {
                                uint64_t v = eval_const_expr_with_params(pm->value.get(), params);
                                uint32_t w = st->members[i].width;
                                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                                total |= ((v & mask) << offsets[i]);
                                break;
                            }
                        }
                    } else if (pos_idx < n) {
                        uint64_t v = eval_const_expr_with_params(pm->value.get(), params);
                        uint32_t w = st->members[pos_idx].width;
                        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                        total |= ((v & mask) << offsets[pos_idx]);
                        pos_idx++;
                    }
                } else if (pos_idx < n) {
                    uint64_t v = eval_const_expr_with_params(elem.get(), params);
                    uint32_t w = st->members[pos_idx].width;
                    uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                    total |= ((v & mask) << offsets[pos_idx]);
                    pos_idx++;
                }
            }
            return total;
        }

        uint64_t total = 0;
        for (auto& el : ucat->elements) {
            uint64_t v = eval_const_expr_with_params(el.get(), params);
            total = (total << 8) | (v & 0xFF);
        }
        return total;
    }
    return 0;
}

uint64_t Parser::eval_const_expr(ExpressionNode* expr) {
    std::unordered_map<std::string, uint64_t> empty_map;
    return eval_const_expr_with_params(expr, empty_map);
}

TypeInferenceResult Parser::parse_type_spec_from_type_op() {
    expect(TokenType::TOKEN_TYPE, "Expected 'type'");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'type'");
    if (current.type == TokenType::TOKEN_RPAREN) {
        throw std::runtime_error("[CAS-DTINPCIL] type() requires an argument per IEEE 1800-2023 section 6.23");
    }

    TypeInferenceResult res;

    // 1. Primitive keyword directly inside type(...)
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
        std::string kw = current.text;
        advance();
        if (kw == "int" || kw == "integer") {
            res.width = 32; res.is_signed = true; res.type_name = "int";
        } else if (kw == "byte") {
            res.width = 8; res.is_signed = true; res.type_name = "byte";
        } else if (kw == "shortint") {
            res.width = 16; res.is_signed = true; res.type_name = "shortint";
        } else if (kw == "longint") {
            res.width = 64; res.is_signed = true; res.type_name = "longint";
        } else if (kw == "time") {
            res.width = 64; res.is_signed = false; res.type_name = "time";
        } else if (kw == "shortreal") {
            res.width = 32; res.type_name = "shortreal";
        } else if (kw == "string" || kw == "real" || kw == "chandle") {
            res.width = 64; res.type_name = kw;
        } else {
            // logic, bit, reg
            res.width = 1;
            res.type_name = kw;
            if (match(TokenType::TOKEN_LBRACKET)) {
                auto msb_e = parse_expression();
                expect(TokenType::TOKEN_COLON, "Expected ':' in dimension");
                auto lsb_e = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) m = nm->aval;
                if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) l = nl->aval;
                res.width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                res.msb = std::move(msb_e);
                res.lsb = std::move(lsb_e);
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing type()");
        return res;
    }

    // 2. An expression or identifier
    std::string full_name = "";
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_RPAREN) {
        full_name = current.text;
        advance();
    } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON) {
        std::string ident = current.text;
        advance(); advance();
        std::string sub = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '::'");
        full_name = ident + "::" + sub;
    } else {
        auto expr = parse_expression();
        if (auto id = dynamic_cast<IdentifierNode*>(expr.get())) {
            full_name = id->name;
        } else if (expr) {
            std::function<std::string(const ExpressionNode*)> find_first_id = [&](const ExpressionNode* e) -> std::string {
                if (!e) return "";
                if (auto id_node = dynamic_cast<const IdentifierNode*>(e)) return id_node->name;
                if (auto b = dynamic_cast<const BinaryOpNode*>(e)) {
                    std::string l = find_first_id(b->lhs.get());
                    if (!l.empty()) return l;
                    return find_first_id(b->rhs.get());
                }
                if (auto u = dynamic_cast<const UnaryOpNode*>(e)) return find_first_id(u->operand.get());
                return "";
            };
            std::string sample_id = find_first_id(expr.get());
            if (!sample_id.empty()) {
                full_name = sample_id;
            }
        }
    }

    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing type()");

    // Now resolve full_name:
    if (auto en = get_enum_typedef(full_name)) {
        res.width = en->base_width;
        res.is_signed = en->is_signed;
        res.type_name = full_name;
        return res;
    }
    if (auto st = get_struct_typedef(full_name)) {
        res.width = st->total_width;
        res.is_signed = st->is_signed;
        res.type_name = full_name;
        return res;
    }
    if (is_class(full_name)) {
        res.width = 64;
        res.is_class_handle = true;
        res.class_type_name = full_name;
        res.type_name = full_name;
        return res;
    }

    // Check local variables
    if (auto loc = lookup_local_decl_var(full_name)) {
        res.width = loc->width;
        res.is_signed = loc->is_signed;
        res.type_name = loc->type_name;
        if (loc->msb) res.msb = loc->msb->clone();
        if (loc->lsb) res.lsb = loc->lsb->clone();
        return res;
    }

    // Check current module ports & signals
    if (current_parsing_module) {
        for (const auto& p : current_parsing_module->ports) {
            if (p.name == full_name) {
                res.is_signed = p.is_signed;
                res.type_name = p.type_name;
                res.is_class_handle = p.is_class_handle;
                res.class_type_name = p.class_type_name;
                res.is_covergroup_handle = p.is_covergroup_handle;
                res.covergroup_type_name = p.covergroup_type_name;
                res.is_virtual_interface = p.is_virtual_interface;
                res.interface_name = p.interface_name;
                res.modport_name = p.modport_name;
                if (p.msb_expr) {
                    res.msb = p.msb_expr->clone();
                    if (p.lsb_expr) res.lsb = p.lsb_expr->clone();
                    int64_t m = 0, l = 0;
                    if (auto nm = dynamic_cast<NumberNode*>(p.msb_expr.get())) m = nm->aval;
                    if (auto nl = dynamic_cast<NumberNode*>(p.lsb_expr.get())) l = nl->aval;
                    res.width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                } else {
                    res.width = 1;
                }
                return res;
            }
        }
        for (const auto& s : current_parsing_module->signals) {
            if (s.name == full_name) {
                res.is_signed = s.is_signed;
                res.type_name = s.type_name;
                res.is_class_handle = s.is_class_handle;
                res.class_type_name = s.class_type_name;
                res.is_covergroup_handle = s.is_covergroup_handle;
                res.covergroup_type_name = s.covergroup_type_name;
                res.is_virtual_interface = s.is_virtual_interface;
                res.interface_name = s.interface_name;
                res.modport_name = s.modport_name;
                if (s.msb_expr) {
                    res.msb = s.msb_expr->clone();
                    if (s.lsb_expr) res.lsb = s.lsb_expr->clone();
                    int64_t m = 0, l = 0;
                    if (auto nm = dynamic_cast<NumberNode*>(s.msb_expr.get())) m = nm->aval;
                    if (auto nl = dynamic_cast<NumberNode*>(s.lsb_expr.get())) l = nl->aval;
                    res.width = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                } else {
                    res.width = 1;
                }
                return res;
            }
        }
    }

    throw std::runtime_error("[CAS-DTINPCIL] Argument of type() cannot be statically resolved per IEEE 1800-2023 section 6.23: '" + full_name + "'");
}

std::string Parser::resolve_type_from_type_op(const TypeOpNode* ton) const {
    if (!ton) return "";
    if (!ton->type_name_arg.empty()) {
        auto en = get_enum_typedef(ton->type_name_arg);
        if (en) return "enum " + ton->type_name_arg;
        auto st = get_struct_typedef(ton->type_name_arg);
        if (st) return "struct " + ton->type_name_arg;
        return ton->type_name_arg;
    }
    if (!ton->target_expr) return "";

    if (auto id = dynamic_cast<IdentifierNode*>(ton->target_expr.get())) {
        std::string name = id->name;
        if (name == "int" || name == "byte" || name == "shortint" || name == "longint" ||
            name == "integer" || name == "time" || name == "string" || name == "real" ||
            name == "shortreal" || name == "realtime" || name == "chandle" || name == "void") return name;
        if (name == "logic" || name == "bit" || name == "reg") return name;

        if (auto loc = lookup_local_decl_var(name)) {
            if (!loc->type_name.empty() && loc->type_name != "logic" && loc->type_name != "bit" && loc->type_name != "reg") {
                auto en = get_enum_typedef(loc->type_name);
                if (en) return "enum " + loc->type_name;
                auto st = get_struct_typedef(loc->type_name);
                if (st) return "struct " + loc->type_name;
                return loc->type_name;
            }
            if (loc->msb) {
                int64_t m = 0, l = 0;
                if (auto nm = dynamic_cast<NumberNode*>(loc->msb.get())) m = nm->aval;
                if (loc->lsb) {
                    if (auto nl = dynamic_cast<NumberNode*>(loc->lsb.get())) l = nl->aval;
                }
                std::string base = (loc->type_name == "bit") ? "bit" : "logic";
                return base + "[" + std::to_string(m) + ":" + std::to_string(l) + "]";
            }
            if (loc->width > 1) {
                std::string base = (loc->type_name == "bit") ? "bit" : "logic";
                return base + "[" + std::to_string(loc->width - 1) + ":0]";
            }
            return (loc->type_name == "bit") ? "bit" : "logic";
        }

        if (current_parsing_module) {
            for (const auto& p : current_parsing_module->ports) {
                if (p.name == name) {
                    if (!p.type_name.empty()) {
                        auto en = get_enum_typedef(p.type_name);
                        if (en) return "enum " + p.type_name;
                        auto st = get_struct_typedef(p.type_name);
                        if (st) return "struct " + p.type_name;
                        return p.type_name;
                    }
                    if (p.msb_expr) {
                        int64_t m = 0, l = 0;
                        if (auto nm = dynamic_cast<NumberNode*>(p.msb_expr.get())) m = nm->aval;
                        if (p.lsb_expr) {
                            if (auto nl = dynamic_cast<NumberNode*>(p.lsb_expr.get())) l = nl->aval;
                        }
                        return "logic[" + std::to_string(m) + ":" + std::to_string(l) + "]";
                    }
                    return "logic";
                }
            }
            for (const auto& s : current_parsing_module->signals) {
                if (s.name == name) {
                    if (!s.type_name.empty()) {
                        auto en = get_enum_typedef(s.type_name);
                        if (en) return "enum " + s.type_name;
                        auto st = get_struct_typedef(s.type_name);
                        if (st) return "struct " + s.type_name;
                        return s.type_name;
                    }
                    if (s.msb_expr) {
                        int64_t m = 0, l = 0;
                        if (auto nm = dynamic_cast<NumberNode*>(s.msb_expr.get())) m = nm->aval;
                        if (s.lsb_expr) {
                            if (auto nl = dynamic_cast<NumberNode*>(s.lsb_expr.get())) l = nl->aval;
                        }
                        return "logic[" + std::to_string(m) + ":" + std::to_string(l) + "]";
                    }
                    return "logic";
                }
            }
        }

        auto en = get_enum_typedef(name);
        if (en) return "enum " + name;
        auto st = get_struct_typedef(name);
        if (st) return "struct " + name;
    }

    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(ton->target_expr.get())) {
        std::string full = sma->class_type_name + "::" + sma->member_name;
        auto en = get_enum_typedef(full);
        if (en) return "enum " + full;
        auto st = get_struct_typedef(full);
        if (st) return "struct " + full;
        return full;
    }

    return "";
}

