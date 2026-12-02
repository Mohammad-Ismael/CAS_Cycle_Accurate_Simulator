#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::shared_ptr<LoopGenerateNode> Parser::parse_generate_for(ModuleNode* mod) {
    expect(TokenType::TOKEN_FOR, "Expected 'for' in loop generate");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'for'");
    bool inline_genvar = false;
    if (match(TokenType::TOKEN_GENVAR)) {
        inline_genvar = true;
    }
    std::string gname = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar identifier in for loop header");
    if (!inline_genvar) {
        mod->genvars.insert(gname);
    }
    expect(TokenType::TOKEN_EQUAL, "Expected '=' in for loop header");
    auto init_e = parse_expression();
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after for loop init");
    auto cond_e = parse_expression();
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after for loop condition");
    
    std::string step_op = "=";
    std::unique_ptr<ExpressionNode> step_e = nullptr;
    if (match(TokenType::TOKEN_PLUS_PLUS)) {
        step_op = "++";
        expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar name after '++'");
    } else if (match(TokenType::TOKEN_MINUS_MINUS)) {
        step_op = "--";
        expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar name after '--'");
    } else {
        std::string step_target = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar identifier in step");
        if (match(TokenType::TOKEN_PLUS_PLUS)) {
            step_op = "++";
        } else if (match(TokenType::TOKEN_MINUS_MINUS)) {
            step_op = "--";
        } else if (match(TokenType::TOKEN_PLUS_EQUAL)) {
            step_op = "+=";
            step_e = parse_expression();
        } else if (match(TokenType::TOKEN_MINUS_EQUAL)) {
            step_op = "-=";
            step_e = parse_expression();
        } else if (match(TokenType::TOKEN_EQUAL)) {
            step_op = "=";
            step_e = parse_expression();
        }
    }
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing for loop header");

    auto loop = std::make_shared<LoopGenerateNode>();
    loop->genvar_name = gname;
    loop->init_expr = std::move(init_e);
    loop->cond_expr = std::move(cond_e);
    loop->step_op = step_op;
    loop->step_expr = std::move(step_e);

    if (match(TokenType::TOKEN_BEGIN)) {
        if (match(TokenType::TOKEN_COLON)) {
            loop->block_label = current.text;
            loop->body->label = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected block label after ':'");
        }
        while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
            parse_generate_item(mod, loop->body.get());
        }
        expect(TokenType::TOKEN_END, "Expected 'end' closing generate block");
        if (match(TokenType::TOKEN_COLON)) {
            match(TokenType::TOKEN_IDENTIFIER);
        }
    } else {
        parse_generate_item(mod, loop->body.get());
    }
    return loop;
}

std::shared_ptr<IfGenerateNode> Parser::parse_generate_if(ModuleNode* mod) {
    expect(TokenType::TOKEN_IF, "Expected 'if' in conditional generate");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if'");
    auto cond_e = parse_expression();
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing if condition");

    auto if_node = std::make_shared<IfGenerateNode>();
    if_node->cond_expr = std::move(cond_e);

    if (match(TokenType::TOKEN_BEGIN)) {
        if (match(TokenType::TOKEN_COLON)) {
            if_node->then_label = current.text;
            if_node->then_block->label = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected block label after ':'");
        }
        while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
            parse_generate_item(mod, if_node->then_block.get());
        }
        expect(TokenType::TOKEN_END, "Expected 'end' closing generate block");
        if (match(TokenType::TOKEN_COLON)) {
            match(TokenType::TOKEN_IDENTIFIER);
        }
    } else {
        parse_generate_item(mod, if_node->then_block.get());
    }

    if (match(TokenType::TOKEN_ELSE)) {
        if_node->has_else = true;
        if (match(TokenType::TOKEN_BEGIN)) {
            if (match(TokenType::TOKEN_COLON)) {
                if_node->else_label = current.text;
                if_node->else_block->label = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected block label after ':'");
            }
            while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
                parse_generate_item(mod, if_node->else_block.get());
            }
            expect(TokenType::TOKEN_END, "Expected 'end' closing generate block");
            if (match(TokenType::TOKEN_COLON)) {
                match(TokenType::TOKEN_IDENTIFIER);
            }
        } else {
            parse_generate_item(mod, if_node->else_block.get());
        }
    }
    return if_node;
}

std::shared_ptr<CaseGenerateNode> Parser::parse_generate_case(ModuleNode* mod) {
    expect(TokenType::TOKEN_CASE, "Expected 'case' in case generate");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'case'");
    auto sel_e = parse_expression();
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing case select");

    auto case_node = std::make_shared<CaseGenerateNode>();
    case_node->select_expr = std::move(sel_e);

    while (current.type != TokenType::TOKEN_ENDCASE && current.type != TokenType::TOKEN_EOF) {
        CaseGenerateItem item;
        item.block = std::make_unique<GenerateBlock>();
        if (match(TokenType::TOKEN_DEFAULT)) {
            match(TokenType::TOKEN_COLON);
            item.is_default = true;
        } else {
            while (true) {
                item.match_exprs.push_back(parse_expression());
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_COLON, "Expected ':' after case item");
        }
        if (match(TokenType::TOKEN_BEGIN)) {
            if (match(TokenType::TOKEN_COLON)) {
                item.label = current.text;
                item.block->label = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected block label after ':'");
            }
            while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
                parse_generate_item(mod, item.block.get());
            }
            expect(TokenType::TOKEN_END, "Expected 'end' closing generate block");
            if (match(TokenType::TOKEN_COLON)) {
                match(TokenType::TOKEN_IDENTIFIER);
            }
        } else {
            parse_generate_item(mod, item.block.get());
        }
        case_node->items.push_back(std::move(item));
    }
    expect(TokenType::TOKEN_ENDCASE, "Expected 'endcase'");
    return case_node;
}

void Parser::parse_generate_item(ModuleNode* mod, GenerateBlock* blk) {
    if (match(TokenType::TOKEN_SEMICOLON)) return;
    if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
        current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO ||
        (current.type == TokenType::TOKEN_IDENTIFIER && current.text.size() > 1 && current.text[0] == '$')) {
        auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
        proc->body.push_back(parse_statement());
        if (blk) blk->processes.push_back(std::move(proc));
        else if (mod) mod->processes.push_back(std::move(proc));
        return;
    }
    if (current.type == TokenType::TOKEN_IMPORT) {
        if (peek_token().type == TokenType::TOKEN_STRING) {
            auto dpi = parse_dpi_import();
            if (dpi) {
                std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                if (mod) {
                    mod->dpi_imports.push_back(sdpi);
                    mod->dpi_import_map[sdpi->sv_name] = sdpi.get();
                }
                dpi_import_map[sdpi->sv_name] = sdpi;
            }
            return;
        } else {
            advance(); // consume 'import'
            while (true) {
                std::string pkg_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected package name in import");
                expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after package name in import");
                if (match(TokenType::TOKEN_STAR)) {
                    if (mod && std::find(mod->wildcard_imports.begin(), mod->wildcard_imports.end(), pkg_name) == mod->wildcard_imports.end()) {
                        mod->wildcard_imports.push_back(pkg_name);
                    }
                } else {
                    std::string sym_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected symbol name or '*' in import");
                    if (mod) mod->explicit_imports[sym_name] = {pkg_name, sym_name};
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after import statement");
            return;
        }
    }
    if (current.type == TokenType::TOKEN_EXPORT) {
        auto exp = parse_dpi_export();
        if (exp) {
            std::shared_ptr<DpiExportNode> sexp = std::move(exp);
            if (mod) {
                mod->dpi_exports.push_back(sexp);
                mod->dpi_export_map[sexp->c_name] = sexp.get();
                mod->dpi_export_map[sexp->sv_name] = sexp.get();
            }
            dpi_export_map[sexp->c_name] = sexp;
            dpi_export_map[sexp->sv_name] = sexp;
            global_dpi_exports.push_back(sexp);
        }
        return;
    }
    if (match(TokenType::TOKEN_DEFPARAM)) {
        while (true) {
            std::string hier_path = current.text;
            std::string cur_file = current.filename;
            size_t cur_line = current.line;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected hierarchical identifier in defparam");
            while (match(TokenType::TOKEN_DOT)) {
                hier_path += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in defparam");
            }
            expect(TokenType::TOKEN_EQUAL, "Expected '=' in defparam assignment");
            auto expr = parse_expression();
            mod->defparams.push_back(DefparamItemNode(hier_path, std::move(expr), cur_file, cur_line));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after defparam statement");
        return;
    }
    if (match(TokenType::TOKEN_BEGIN)) {
        std::string gen_label = "";
        if (match(TokenType::TOKEN_COLON)) {
            gen_label = current.text;
            match(TokenType::TOKEN_IDENTIFIER);
        }
        while (current.type != TokenType::TOKEN_END && current.type != TokenType::TOKEN_EOF) {
            parse_generate_item(mod, blk);
        }
        expect(TokenType::TOKEN_END, "Expected 'end'");
        if (match(TokenType::TOKEN_COLON)) {
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                if (!gen_label.empty() && current.text != gen_label) {
                    throw std::runtime_error("Generate block end label '" + current.text + "' does not match begin label '" + gen_label + "'");
                }
                advance();
            }
        }
        return;
    }
    if (current.type == TokenType::TOKEN_TYPEDEF) {
        auto td = parse_typedef();
        if (td && td->enum_type) {
            for (const auto& m : td->enum_type->members) {
                ParameterDef pdef;
                pdef.name = m.first;
                pdef.default_expr = std::make_unique<NumberNode>(m.second.aval, m.second.bval, td->enum_type->base_width);
                if (blk) blk->parameters.push_back(pdef);
                mod->parameters.push_back(std::move(pdef));
            }
        }
        if (td && !td->base_type.empty()) {
            mod->simple_typedefs[td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
        }
        mod->typedefs.push_back(std::move(td));
        return;
    }
    if (current.type == TokenType::TOKEN_ENUM) {
        advance(); // consume enum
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
                    if (blk) blk->parameters.push_back(pdef);
                    if (mod) mod->parameters.push_back(std::move(pdef));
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
                if (blk) blk->parameters.push_back(pdef);
                if (mod) mod->parameters.push_back(std::move(pdef));
                current_val++;
                current_bval = 0;
            }
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_RBRACE, "Expected '}' closing enum member list");

        std::string anon_enum_name = "__anon_enum_" + std::to_string(anon_struct_counter++);
        typedef_map[anon_enum_name] = enum_node;
        if (mod) {
            mod->enum_typedefs[anon_enum_name] = enum_node;
            mod->typedefs.push_back(std::make_unique<TypedefNode>(anon_enum_name, enum_node));
        }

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
                if (blk) blk->processes.push_back(std::move(init_proc));
                else if (mod) mod->processes.push_back(std::move(init_proc));
            }
            if (blk) blk->signals.push_back(std::move(sig));
            else if (mod) mod->signals.push_back(std::move(sig));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after enum signal declaration");
        return;
    }
    if (match(TokenType::TOKEN_FUNCTION)) {
        auto fn = parse_function();
        if (fn) {
            mod->functions.push_back(std::move(fn));
        }
        return;
    }
    if (match(TokenType::TOKEN_TASK)) {
        auto t = parse_task();
        if (t) {
            mod->tasks.push_back(std::move(t));
        }
        return;
    }
    if (match(TokenType::TOKEN_GENVAR)) {
        while (true) {
            std::string gname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected genvar identifier");
            mod->genvars.insert(gname);
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after genvar declaration");
        return;
    }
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
                    mod->simple_typedefs[pname] = SimpleTypedef(pname, def_type, 32, false);
                    simple_typedef_map[pname] = SimpleTypedef(pname, def_type, 32, false);
                    global_simple_typedefs[pname] = 32;
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
            return;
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
               (!has_type && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON)) {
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
                if (match(TokenType::TOKEN_RBRACKET)) {
                    has_range = true;
                    continue;
                }
                p_msb = parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    p_lsb = parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                has_range = true;
            }
        }
        while (match(TokenType::TOKEN_LBRACKET)) {
            if (match(TokenType::TOKEN_RBRACKET)) {
                has_range = true;
                continue;
            }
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
            bool is_dyn_param = false;
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_RBRACKET)) {
                    is_dyn_param = true;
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
            ParameterDef pdef(pname, std::move(val_expr), is_local, ptype);
            pdef.is_dynamic_array = is_dyn_param;
            if (has_range && p_msb) {
                pdef.has_range = true;
                pdef.msb_expr = p_msb->clone();
                if (p_lsb) pdef.lsb_expr = p_lsb->clone();
            }
            pdef.is_signed = is_signed;
            if (blk) blk->parameters.push_back(pdef);
            mod->parameters.push_back(std::move(pdef));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
        return;
    }
    if (current.type == TokenType::TOKEN_UNIQUE || current.type == TokenType::TOKEN_UNIQUE0 || current.type == TokenType::TOKEN_PRIORITY) {
        std::string mod_name = current.text;
        advance();
        if (current.type == TokenType::TOKEN_IF) {
            auto node = parse_generate_if(mod);
            if (blk) blk->nested_generates.push_back(node);
            else mod->generate_nodes.push_back(node);
            return;
        } else if (current.type == TokenType::TOKEN_CASE) {
            auto node = parse_generate_case(mod);
            if (blk) blk->nested_generates.push_back(node);
            else mod->generate_nodes.push_back(node);
            return;
        } else {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '" + mod_name + "' modifier can only prefix an 'if' or 'case' statement per IEEE 1800-2023 section 12.5");
        }
    }
    if (current.type == TokenType::TOKEN_FOR) {
        auto node = parse_generate_for(mod);
        if (blk) blk->nested_generates.push_back(node);
        else mod->generate_nodes.push_back(node);
        return;
    }
    if (current.type == TokenType::TOKEN_IF) {
        auto node = parse_generate_if(mod);
        if (blk) blk->nested_generates.push_back(node);
        else mod->generate_nodes.push_back(node);
        return;
    }
    if (current.type == TokenType::TOKEN_CASE) {
        auto node = parse_generate_case(mod);
        if (blk) blk->nested_generates.push_back(node);
        else mod->generate_nodes.push_back(node);
        return;
    }
    if (match(TokenType::TOKEN_GENERATE)) {
        while (current.type != TokenType::TOKEN_ENDGENERATE && current.type != TokenType::TOKEN_EOF) {
            parse_generate_item(mod, blk);
        }
        expect(TokenType::TOKEN_ENDGENERATE, "Expected 'endgenerate'");
        return;
    }
    if (match(TokenType::TOKEN_ASSIGN)) {
        if (match(TokenType::TOKEN_LPAREN)) {
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                advance();
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' after drive strength in assign");
        }
        if (match(TokenType::TOKEN_HASH)) {
            if (match(TokenType::TOKEN_LPAREN)) {
                parse_expression();
                expect(TokenType::TOKEN_RPAREN, "Expected ')' after delay in assign");
            } else {
                advance();
            }
        }
        while (true) {
            if (match(TokenType::TOKEN_LBRACE)) {
                std::vector<std::string> concat_targets;
                std::vector<std::unique_ptr<ExpressionNode>> concat_target_exprs;
                while (current.type != TokenType::TOKEN_RBRACE && current.type != TokenType::TOKEN_EOF) {
                    std::string t = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier in concatenation target list");
                    while (match(TokenType::TOKEN_DOT)) {
                        t += "." + current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in concat target");
                    }
                    std::unique_ptr<ExpressionNode> target_expr = nullptr;
                    if (match(TokenType::TOKEN_LBRACKET)) {
                        auto idx_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                            inode->is_plus_colon = true;
                            target_expr = std::move(inode);
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            auto w_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(w_expr));
                            inode->is_minus_colon = true;
                            target_expr = std::move(inode);
                        } else if (match(TokenType::TOKEN_COLON)) {
                            auto lsb_expr = parse_expression();
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            auto inode = std::make_unique<IndexSelectNode>(t, std::move(idx_expr), std::move(lsb_expr));
                            inode->is_part_select = true;
                            target_expr = std::move(inode);
                        } else {
                            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                            target_expr = std::make_unique<IndexSelectNode>(t, std::move(idx_expr));
                        }
                    } else {
                        target_expr = std::make_unique<IdentifierNode>(t);
                    }
                    concat_targets.push_back(t);
                    concat_target_exprs.push_back(std::move(target_expr));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RBRACE, "Expected '}' closing concatenation target list");
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in assign statement");
                auto rhs = parse_expression();
                auto ca = std::make_unique<ContinuousAssignNode>("", std::move(rhs));
                ca->concat_targets = std::move(concat_targets);
                ca->concat_target_exprs = std::move(concat_target_exprs);
                if (blk) blk->continuous_assigns.push_back(std::move(ca));
                else mod->continuous_assigns.push_back(std::move(ca));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            std::string target = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected target identifier in assign");
            while (match(TokenType::TOKEN_DOT)) {
                target += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in assign target");
            }
            std::unique_ptr<ExpressionNode> target_idx = nullptr;
            if (match(TokenType::TOKEN_LBRACKET)) {
                auto idx_expr = parse_expression();
                if (match(TokenType::TOKEN_PLUS_COLON)) {
                    auto w_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(w_expr));
                    inode->is_plus_colon = true;
                    target_idx = std::move(inode);
                } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                    auto w_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(w_expr));
                    inode->is_minus_colon = true;
                    target_idx = std::move(inode);
                } else if (match(TokenType::TOKEN_COLON)) {
                    auto lsb_expr = parse_expression();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    auto inode = std::make_unique<IndexSelectNode>(target, std::move(idx_expr), std::move(lsb_expr));
                    inode->is_part_select = true;
                    target_idx = std::move(inode);
                } else {
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in assign target");
                    target_idx = std::make_unique<IndexSelectNode>(target, std::move(idx_expr));
                }
                if (match(TokenType::TOKEN_LBRACKET)) {
                    if (auto inode = dynamic_cast<IndexSelectNode*>(target_idx.get())) {
                        inode->has_bit_select = true;
                        inode->bit_msb_expr = parse_expression();
                        if (match(TokenType::TOKEN_PLUS_COLON)) {
                            inode->bit_lsb_expr = parse_expression();
                            inode->is_plus_colon = true;
                        } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                            inode->bit_lsb_expr = parse_expression();
                            inode->is_minus_colon = true;
                        } else if (match(TokenType::TOKEN_COLON)) {
                            inode->bit_lsb_expr = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select in assign target");
                        while (match(TokenType::TOKEN_LBRACKET)) {
                            auto extra = parse_expression();
                            if (match(TokenType::TOKEN_COLON)) {
                                auto lsb = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(lsb));
                                inode->extra_indices.push_back(std::move(part_node));
                            } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                                auto w = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                                part_node->is_plus_colon = true;
                                inode->extra_indices.push_back(std::move(part_node));
                            } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                                auto w = parse_expression();
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select in assign target");
                                auto part_node = std::make_unique<IndexSelectNode>("", std::move(extra), std::move(w));
                                part_node->is_minus_colon = true;
                                inode->extra_indices.push_back(std::move(part_node));
                            } else {
                                expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing index in assign target");
                                inode->extra_indices.push_back(std::move(extra));
                            }
                        }
                    }
                }
            }
            std::string member_name = "";
            std::unique_ptr<ExpressionNode> member_msb = nullptr;
            std::unique_ptr<ExpressionNode> member_lsb = nullptr;
            bool has_mem_sel = false;
            bool is_part_sel = false;
            bool is_indexed_part_sel = false;
            bool is_plus_c = true;
            while (match(TokenType::TOKEN_DOT)) {
                if (!member_name.empty()) member_name += ".";
                member_name += current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in assign target");
                if (match(TokenType::TOKEN_LBRACKET)) {
                    has_mem_sel = true;
                    member_msb = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        is_part_sel = true;
                        member_lsb = parse_expression();
                    } else if (match(TokenType::TOKEN_PLUS_COLON)) {
                        is_part_sel = true;
                        is_indexed_part_sel = true;
                        is_plus_c = true;
                        member_lsb = parse_expression();
                    } else if (match(TokenType::TOKEN_MINUS_COLON)) {
                        is_part_sel = true;
                        is_indexed_part_sel = true;
                        is_plus_c = false;
                        member_lsb = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in member select in assign target");
                }
            }
            expect(TokenType::TOKEN_EQUAL, "Expected '=' in assign statement");
            auto rhs = parse_expression();
            auto ca = std::make_unique<ContinuousAssignNode>(target, std::move(rhs));
            ca->target_index_expr = std::move(target_idx);
            ca->member_name = member_name;
            ca->has_member_select = has_mem_sel;
            ca->is_part_select = is_part_sel;
            ca->is_indexed_part_select = is_indexed_part_sel;
            ca->is_plus_colon = is_plus_c;
            ca->member_msb_expr = std::move(member_msb);
            ca->member_lsb_expr = std::move(member_lsb);
            if (blk) blk->continuous_assigns.push_back(std::move(ca));
            else mod->continuous_assigns.push_back(std::move(ca));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assign");
        return;
    }
    if (match(TokenType::TOKEN_ALWAYS_FF)) {
        auto proc = parse_always_ff();
        proc->is_always_ff = true;
        if (blk) blk->processes.push_back(std::move(proc));
        else mod->processes.push_back(std::move(proc));
        return;
    }
    if (match(TokenType::TOKEN_ALWAYS_COMB)) {
        auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
        proc->is_always_comb = true;
        proc->body = parse_statement_or_block();
        if (blk) blk->processes.push_back(std::move(proc));
        else mod->processes.push_back(std::move(proc));
        return;
    }
    if (match(TokenType::TOKEN_ALWAYS_LATCH)) {
        auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
        proc->is_always_latch = true;
        proc->body = parse_statement_or_block();
        if (blk) blk->processes.push_back(std::move(proc));
        else mod->processes.push_back(std::move(proc));
        return;
    }
    if (match(TokenType::TOKEN_ALWAYS)) {
        if (current.type == TokenType::TOKEN_AT) {
            advance();
            if (match(TokenType::TOKEN_STAR)) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                proc->body = parse_statement_or_block();
                if (blk) blk->processes.push_back(std::move(proc));
                else mod->processes.push_back(std::move(proc));
                return;
            }
            if (match(TokenType::TOKEN_LPAREN)) {
                if (match(TokenType::TOKEN_STAR)) {
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                    auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                    proc->body = parse_statement_or_block();
                    if (blk) blk->processes.push_back(std::move(proc));
                    else mod->processes.push_back(std::move(proc));
                    return;
                }
                auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
                while (true) {
                    EdgeType edge = EdgeType::LEVEL;
                    if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
                    else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;
                    else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "edge") {
                        advance();
                        edge = EdgeType::LEVEL;
                    }
                    int paren_count = 0;
                    while (match(TokenType::TOKEN_LPAREN)) paren_count++;
                    if (current.type == TokenType::TOKEN_NOT || current.type == TokenType::TOKEN_TILDE ||
                        current.type == TokenType::TOKEN_AND || current.type == TokenType::TOKEN_OR_BIT) {
                        advance();
                    }
                    std::string sig = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected signal name in sensitivity list");
                    while (current.type == TokenType::TOKEN_DOT || current.type == TokenType::TOKEN_LBRACKET) {
                        if (match(TokenType::TOKEN_DOT)) {
                            sig += "." + current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sensitivity list");
                        } else if (match(TokenType::TOKEN_LBRACKET)) {
                            sig += "[" + current.text;
                            advance();
                            while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) {
                                sig += current.text;
                                advance();
                            }
                            if (match(TokenType::TOKEN_RBRACKET)) sig += "]";
                        }
                    }
                    while (paren_count > 0 && match(TokenType::TOKEN_RPAREN)) paren_count--;
                    if (match(TokenType::TOKEN_IFF)) {
                        parse_expression();
                    } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "iff") {
                        advance();
                        parse_expression();
                    }
                    proc->sensitivity_list.push_back({edge, sig});
                    if (match(TokenType::TOKEN_OR) || match(TokenType::TOKEN_GATE_OR) || match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                proc->body = parse_statement_or_block();
                if (blk) blk->processes.push_back(std::move(proc));
                else mod->processes.push_back(std::move(proc));
            } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
                std::string sig = current.text;
                advance();
                while (match(TokenType::TOKEN_DOT)) {
                    sig += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in sensitivity list");
                }
                proc->sensitivity_list.push_back({EdgeType::LEVEL, sig});
                proc->body = parse_statement_or_block();
                if (blk) blk->processes.push_back(std::move(proc));
                else mod->processes.push_back(std::move(proc));
            }
        } else {
            auto proc = std::make_unique<ProcessNode>(ProcessType::ALWAYS);
            proc->body = parse_statement_or_block();
            if (blk) blk->processes.push_back(std::move(proc));
            else mod->processes.push_back(std::move(proc));
        }
        return;
    }
    if (match(TokenType::TOKEN_INITIAL)) {
        auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
        proc->body = parse_statement_or_block();
        if (blk) blk->processes.push_back(std::move(proc));
        else mod->processes.push_back(std::move(proc));
        return;
    }
    if (match(TokenType::TOKEN_FINAL)) {
        in_final_procedure = true;
        auto proc = std::make_unique<ProcessNode>(ProcessType::FINAL);
        proc->body = parse_statement_or_block();
        in_final_procedure = false;
        if (blk) blk->processes.push_back(std::move(proc));
        else mod->processes.push_back(std::move(proc));
        return;
    }
    bool is_pkg_scoped_type = (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON_COLON);
    if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_WIRE || 
        current.type == TokenType::TOKEN_WAND  || current.type == TokenType::TOKEN_WOR  || 
        current.type == TokenType::TOKEN_TRI   || current.type == TokenType::TOKEN_REG  || 
        current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_BIT ||
        current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED ||
        is_pkg_scoped_type ||
        (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || is_type_identifier(current.text)))) {
        
        NetKind pkind = NetKind::VAR;
        if (current.type == TokenType::TOKEN_WIRE) pkind = NetKind::WIRE;
        else if (current.type == TokenType::TOKEN_WAND) pkind = NetKind::WAND;
        else if (current.type == TokenType::TOKEN_WOR) pkind = NetKind::WOR;
        else if (current.type == TokenType::TOKEN_TRI) pkind = NetKind::TRI;
        std::string tname = current.text;
        if (is_pkg_scoped_type) {
            advance(); // consume package identifier
            advance(); // consume '::'
            tname += "::" + current.text;
        }
        bool is_signed_sig = (current.type == TokenType::TOKEN_SIGNED || tname == "int" || tname == "byte" || tname == "shortint" || tname == "longint" || tname == "integer");
        advance();

        if (match(TokenType::TOKEN_SIGNED)) {
            is_signed_sig = true;
        } else if (match(TokenType::TOKEN_UNSIGNED)) {
            is_signed_sig = false;
        }

        std::string resolved_type = resolve_imported_type_name(tname);
        auto enum_info = get_enum_typedef(resolved_type);
        auto struct_info = get_struct_typedef(resolved_type);
        const UnpackedArrayTypedef* uarr_info = get_unpacked_array_typedef(resolved_type);
        const VariableDimMetadata* dim_meta = find_type_dim_metadata(resolved_type);
        SimpleTypedef smp_info;
        bool has_smp = get_simple_typedef(resolved_type, smp_info);

        uint32_t width = uarr_info ? uarr_info->elem_width : (struct_info ? struct_info->total_width : (enum_info ? enum_info->base_width : (has_smp ? smp_info.width : 1)));
        if (dim_meta) {
            uint32_t pw = 1;
            for (const auto& d : dim_meta->dimensions) {
                if (!d.is_unpacked) pw *= (uint32_t)d.size();
            }
            if (pw > 1) width = pw;
        }
        if (struct_info || enum_info || has_smp) {
            is_signed_sig = uarr_info ? uarr_info->elem_signed : (struct_info ? struct_info->is_signed : (enum_info ? enum_info->is_signed : (has_smp ? smp_info.is_signed : false)));
        }

        std::vector<AstDimension> packed_dims;
        std::unique_ptr<ExpressionNode> msb = nullptr;
        std::unique_ptr<ExpressionNode> lsb = nullptr;
        while (match(TokenType::TOKEN_LBRACKET)) {
            auto l = parse_expression();
            std::unique_ptr<ExpressionNode> r = nullptr;
            if (match(TokenType::TOKEN_COLON)) {
                r = parse_expression();
            }
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in signal range");
            AstDimension ad;
            ad.left_expr = l->clone();
            ad.right_expr = r ? r->clone() : nullptr;
            ad.is_single = (r == nullptr);
            packed_dims.push_back(std::move(ad));
            if (!msb) {
                msb = std::move(l);
                lsb = std::move(r);
            }
        }
        if (!msb && width > 1) {
            msb = std::make_unique<NumberNode>(width - 1, 32);
            lsb = std::make_unique<NumberNode>(0, 32);
        }

        while (true) {
            std::string sname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier");
            PortNode pnode(sname, "internal", msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_sig, pkind);
            pnode.type_name = tname;
            pnode.packed_dimensions = packed_dims;
            if (tname == "bit" || tname == "byte" || tname == "shortint" || tname == "longint" || tname == "int") {
                pnode.is_2state = true;
            }
            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_DOLLAR)) {
                    pnode.is_queue = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        pnode.queue_bound_expr = parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                    continue;
                } else if (match(TokenType::TOKEN_RBRACKET)) {
                    pnode.is_dynamic_array = true;
                    continue;
                } else if (is_assoc_key_token(current)) {
                    pnode.is_associative_array = true;
                    parse_assoc_key_type(pnode.assoc_key_type, pnode.assoc_key_width);
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                    continue;
                } else {
                    pnode.is_array = true;
                    auto l = parse_expression();
                    std::unique_ptr<ExpressionNode> r = nullptr;
                    bool is_single = true;
                    if (match(TokenType::TOKEN_COLON)) {
                        r = parse_expression();
                        is_single = false;
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in array dimension");
                    AstDimension ad;
                    ad.left_expr = std::move(l);
                    ad.right_expr = std::move(r);
                    ad.is_single = is_single;
                    pnode.unpacked_dimensions.push_back(std::move(ad));
                }
            }

            if (match(TokenType::TOKEN_EQUAL)) {
                auto init_expr = parse_expression();
                pnode.default_value = init_expr->clone();
                if (pkind == NetKind::WIRE) {
                    auto ca = std::make_unique<ContinuousAssignNode>(sname, init_expr->clone());
                    if (blk) blk->continuous_assigns.push_back(std::move(ca));
                    else mod->continuous_assigns.push_back(std::move(ca));
                } else {
                    auto init_proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                    init_proc->is_decl_init = true;
                    init_proc->body.push_back(std::make_unique<BlockingAssignNode>(sname, std::move(init_expr)));
                    if (blk) blk->processes.push_back(std::move(init_proc));
                    else mod->processes.push_back(std::move(init_proc));
                }
            }

            if (blk) blk->signals.push_back(std::move(pnode));
            else mod->signals.push_back(std::move(pnode));
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after signal declaration");
        return;
    }

    if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
        auto asrt = parse_assert_property("");
        if (asrt) {
            if (blk) blk->assertions.push_back(std::move(asrt));
            else if (mod) mod->assertions.push_back(std::move(asrt));
        }
        return;
    }

    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
        std::string label = current.text;
        advance(); // ident
        advance(); // colon
        if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
            auto asrt = parse_assert_property(label);
            if (asrt) {
                if (blk) blk->assertions.push_back(std::move(asrt));
                else if (mod) mod->assertions.push_back(std::move(asrt));
            }
            return;
        }
    }

    if (current.type == TokenType::TOKEN_CLOCKING || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "clocking")) {
        advance();
        if (current.type == TokenType::TOKEN_DEFAULT) advance();
        if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
        while (current.type != TokenType::TOKEN_ENDCLOCKING && current.type != TokenType::TOKEN_EOF) advance();
        if (match(TokenType::TOKEN_ENDCLOCKING)) {}
        return;
    }

    if (current.type == TokenType::TOKEN_IDENTIFIER) {
        std::string mtype = current.text;
        advance();

        std::vector<ParamOverride> param_overrides;
        if (match(TokenType::TOKEN_HASH)) {
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in parameter override list");
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                if (match(TokenType::TOKEN_DOT)) {
                    std::string pname = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter name after '.'");
                    if (match(TokenType::TOKEN_LPAREN)) {
                        std::unique_ptr<ExpressionNode> pval = nullptr;
                        if (current.type != TokenType::TOKEN_RPAREN) {
                            bool is_type_override = (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
                                                     current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_INTEGER ||
                                                     current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION ||
                                                     (current.type == TokenType::TOKEN_IDENTIFIER && 
                                                      (current.text == "int" || current.text == "byte" || current.text == "shortint" || 
                                                       current.text == "longint" || current.text == "string" || current.text == "real" || 
                                                       current.text == "shortreal" || current.text == "type")));
                            if (is_type_override) {
                                std::string type_str = "";
                                int pdepth = 0;
                                int bdepth = 0;
                                int cdepth = 0;
                                while (current.type != TokenType::TOKEN_EOF) {
                                    if (pdepth == 0 && bdepth == 0 && cdepth == 0 && current.type == TokenType::TOKEN_RPAREN) {
                                        break;
                                    }
                                    if (current.type == TokenType::TOKEN_LPAREN) pdepth++;
                                    else if (current.type == TokenType::TOKEN_RPAREN) pdepth--;
                                    else if (current.type == TokenType::TOKEN_LBRACKET) bdepth++;
                                    else if (current.type == TokenType::TOKEN_RBRACKET) bdepth--;
                                    else if (current.type == TokenType::TOKEN_LBRACE) cdepth++;
                                    else if (current.type == TokenType::TOKEN_RBRACE) cdepth--;

                                    if (!type_str.empty() && type_str.back() != ':' && type_str.back() != '[' && type_str.back() != '(' &&
                                        current.text != "::" && current.text != "[" && current.text != "]" && current.text != ")") {
                                        type_str += " ";
                                    }
                                    type_str += current.text;
                                    advance();
                                }
                                pval = std::make_unique<IdentifierNode>(type_str);
                            } else {
                                pval = parse_expression();
                            }
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' in named parameter override");
                        param_overrides.push_back({pname, std::move(pval)});
                    } else {
                        param_overrides.push_back({pname, std::make_unique<IdentifierNode>(pname)});
                    }
                } else {
                    param_overrides.push_back({"", parse_expression()});
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing parameter override list");
        }

        while (true) {
            static uint64_t anon_gate_cnt = 0;
            std::string iname;
            if (current.type == TokenType::TOKEN_LPAREN) {
                iname = "__cas_anon_inst_" + std::to_string(anon_gate_cnt++);
            } else {
                iname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected instance identifier");
            }
            bool is_instance_array = false;
            int64_t arr_msb = 0, arr_lsb = 0;
            std::vector<std::pair<int64_t, int64_t>> inst_dims;
            while (match(TokenType::TOKEN_LBRACKET)) {
                is_instance_array = true;
                int64_t d_msb = 0, d_lsb = 0;
                auto r_msb = parse_expression();
                if (auto num = dynamic_cast<NumberNode*>(r_msb.get())) d_msb = num->aval;
                else {
                    try {
                        d_msb = (int64_t)eval_const_expr(r_msb.get());
                    } catch (...) {}
                }
                if (match(TokenType::TOKEN_COLON)) {
                    auto r_lsb = parse_expression();
                    if (auto num = dynamic_cast<NumberNode*>(r_lsb.get())) d_lsb = num->aval;
                    else {
                        try {
                            d_lsb = (int64_t)eval_const_expr(r_lsb.get());
                        } catch (...) {}
                    }
                } else {
                    d_lsb = 0;
                    d_msb = d_msb > 0 ? (d_msb - 1) : 0;
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in instance range");
                inst_dims.push_back({d_msb, d_lsb});
                arr_msb = d_msb;
                arr_lsb = d_lsb;
            }
            if (match(TokenType::TOKEN_SEMICOLON)) {
                if (is_instance_array) {
                    std::function<void(size_t, const std::string&)> expand_dims = [&](size_t d_idx, const std::string& prefix) {
                        if (d_idx == inst_dims.size()) {
                            auto inst = std::make_unique<InstantiationNode>(mtype, prefix, false);
                            for (const auto& po : param_overrides) {
                                inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                            }
                            if (blk) blk->instantiations.push_back(std::move(inst));
                            else mod->instantiations.push_back(std::move(inst));
                            return;
                        }
                        int64_t low = std::min(inst_dims[d_idx].first, inst_dims[d_idx].second);
                        int64_t high = std::max(inst_dims[d_idx].first, inst_dims[d_idx].second);
                        for (int64_t idx = low; idx <= high; ++idx) {
                            expand_dims(d_idx + 1, prefix + "[" + std::to_string(idx) + "]");
                        }
                    };
                    expand_dims(0, iname);
                } else {
                    auto inst = std::make_unique<InstantiationNode>(mtype, iname, false);
                    for (const auto& po : param_overrides) {
                        inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                    }
                    if (blk) blk->instantiations.push_back(std::move(inst));
                    else mod->instantiations.push_back(std::move(inst));
                }
                break;
            }
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in instance port connections");

            bool positional = false;
            std::vector<PortConnection> conns;
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                if (match(TokenType::TOKEN_COMMA)) {
                    positional = true;
                    conns.push_back({"", nullptr});
                    continue;
                }
                if (match(TokenType::TOKEN_DOT)) {
                    if (match(TokenType::TOKEN_STAR)) {
                        conns.push_back({"*", nullptr});
                    } else {
                        std::string port_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected port name after '.'");
                        if (match(TokenType::TOKEN_LPAREN)) {
                            std::unique_ptr<ExpressionNode> expr = nullptr;
                            if (current.type != TokenType::TOKEN_RPAREN) {
                                expr = parse_expression();
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing port connection");
                            conns.push_back({port_name, std::move(expr)});
                        } else {
                            PortConnection pc;
                            pc.port_name = port_name;
                            pc.expr = std::make_unique<IdentifierNode>(port_name);
                            pc.is_implicit_name_only = true;
                            conns.push_back(std::move(pc));
                        }
                    }
                } else {
                    positional = true;
                    auto expr = parse_expression();
                    conns.push_back({"", std::move(expr)});
                }
                if (match(TokenType::TOKEN_COMMA)) {
                    if (current.type == TokenType::TOKEN_COMMA) {
                        positional = true;
                        conns.push_back({"", nullptr});
                        advance();
                    }
                    continue;
                }
                break;
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing instance port connections");

            if (is_instance_array) {
                if (inst_dims.size() == 1) {
                    int64_t low = std::min(inst_dims[0].first, inst_dims[0].second);
                    int64_t high = std::max(inst_dims[0].first, inst_dims[0].second);
                    int64_t count = high - low + 1;
                    for (int64_t idx = low; idx <= high; ++idx) {
                        std::string elem_name = iname + "[" + std::to_string(idx) + "]";
                        auto inst = std::make_unique<InstantiationNode>(mtype, elem_name, positional);
                        inst->is_array_instance = true;
                        inst->array_index = idx - low;
                        inst->array_count = count;
                        for (const auto& po : param_overrides) {
                            inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                        }
                        for (const auto& pc : conns) {
                            inst->connections.push_back({pc.port_name, pc.expr ? pc.expr->clone() : nullptr, pc.is_implicit_name_only});
                        }
                        if (blk) blk->instantiations.push_back(std::move(inst));
                        else mod->instantiations.push_back(std::move(inst));
                    }
                } else {
                    std::function<void(size_t, const std::string&)> expand_dims = [&](size_t d_idx, const std::string& prefix) {
                        if (d_idx == inst_dims.size()) {
                            auto inst = std::make_unique<InstantiationNode>(mtype, prefix, positional);
                            for (const auto& po : param_overrides) {
                                inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                            }
                            for (const auto& pc : conns) {
                                inst->connections.push_back({pc.port_name, pc.expr ? pc.expr->clone() : nullptr, pc.is_implicit_name_only});
                            }
                            if (blk) blk->instantiations.push_back(std::move(inst));
                            else mod->instantiations.push_back(std::move(inst));
                            return;
                        }
                        int64_t low = std::min(inst_dims[d_idx].first, inst_dims[d_idx].second);
                        int64_t high = std::max(inst_dims[d_idx].first, inst_dims[d_idx].second);
                        for (int64_t idx = low; idx <= high; ++idx) {
                            expand_dims(d_idx + 1, prefix + "[" + std::to_string(idx) + "]");
                        }
                    };
                    expand_dims(0, iname);
                }
            } else {
                auto inst = std::make_unique<InstantiationNode>(mtype, iname, positional);
                for (const auto& po : param_overrides) {
                    inst->param_overrides.push_back({po.param_name, po.expr ? po.expr->clone() : nullptr});
                }
                inst->connections = std::move(conns);
                if (blk) blk->instantiations.push_back(std::move(inst));
                else mod->instantiations.push_back(std::move(inst));
            }
            if (match(TokenType::TOKEN_COMMA)) continue;
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after instance");
            break;
        }
        return;
    }

    advance();
}

