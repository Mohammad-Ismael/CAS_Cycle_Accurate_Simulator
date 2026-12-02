#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::unique_ptr<ExpressionNode> Parser::parse_net_lvalue() {
    std::string name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected net identifier in alias statement");
    while (match(TokenType::TOKEN_DOT)) {
        name += "." + current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in alias statement");
    }
    if (match(TokenType::TOKEN_LBRACKET)) {
        auto msb = parse_expression();
        if (match(TokenType::TOKEN_COLON)) {
            auto lsb = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing part-select range in alias statement");
            return std::make_unique<IndexSelectNode>(name, std::move(msb), std::move(lsb));
        }
        expect(TokenType::TOKEN_RBRACKET, "Expected ']' closing bit-select index in alias statement");
        return std::make_unique<IndexSelectNode>(name, std::move(msb));
    }
    return std::make_unique<IdentifierNode>(name);
}

static std::unordered_map<std::string, std::vector<std::unique_ptr<InstantiationNode>>> g_pending_binds;

std::vector<std::unique_ptr<ModuleNode>> Parser::parse_all() {
    std::vector<std::unique_ptr<ModuleNode>> modules;
    g_pending_binds.clear();

    while (current.type != TokenType::TOKEN_EOF) {
        if (match(TokenType::TOKEN_SEMICOLON)) continue;
        if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
            bool is_local = (current.type == TokenType::TOKEN_LOCALPARAM);
            advance();
            bool has_type = false;
            std::string ptype = "";
            while (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || 
                   current.type == TokenType::TOKEN_WIRE || current.type == TokenType::TOKEN_INTEGER ||
                   current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED || 
                   current.type == TokenType::TOKEN_BIT ||
                   (!has_type && is_type_identifier(current.text)) ||
                   (!has_type && current.type == TokenType::TOKEN_IDENTIFIER && 
                    (current.text == "int" || current.text == "byte" || current.text == "shortint" || 
                     current.text == "longint" || current.text == "unsigned" || current.text == "signed" ||
                     current.text == "string" || current.text == "real" || current.text == "chandle" ||
                     peek_token().type == TokenType::TOKEN_COLON_COLON ||
                     peek_token().type == TokenType::TOKEN_IDENTIFIER ||
                     peek_token().type == TokenType::TOKEN_UNSIGNED ||
                     peek_token().type == TokenType::TOKEN_SIGNED))) {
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
                if (current.type == TokenType::TOKEN_LBRACKET) {
                    advance();
                    parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        parse_expression();
                    }
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                }
            }
            if (match(TokenType::TOKEN_LBRACKET)) {
                parse_expression();
                if (match(TokenType::TOKEN_COLON)) {
                    parse_expression();
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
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
                    pdef.unpacked_dimensions = param_unpacked_dims;
                }
                ParameterDef pdef_cu(pname, pdef.default_expr ? pdef.default_expr->clone() : nullptr, is_local, ptype);
                if (!param_unpacked_dims.empty()) {
                    pdef_cu.is_array = true;
                    pdef_cu.unpacked_dimensions = param_unpacked_dims;
                }
                cu_parameters[current_compilation_unit_id].push_back(std::move(pdef_cu));
                global_parameters.push_back(std::move(pdef));

                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
            continue;
        }

        if (current.type == TokenType::TOKEN_TYPEDEF) {
            auto td = parse_typedef();
            if (td) {
                if (td->struct_type) {
                    global_struct_typedefs[td->type_name] = td->struct_type;
                }
                if (td->enum_type) {
                    global_enum_typedefs[td->type_name] = td->enum_type;
                }
                if (td->width > 0) {
                    global_simple_typedefs[td->type_name] = td->width;
                }
                global_typedefs.push_back(std::move(td));
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_VIRTUAL && peek_token().type == TokenType::TOKEN_CLASS) {
            advance(); // consume 'virtual'
            auto cls = parse_class(false, true);
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                class_map[scls->name] = scls;
                bool found = false;
                for (auto& existing : global_classes) {
                    if (existing->name == scls->name) {
                        existing = scls;
                        found = true;
                        break;
                    }
                }
                if (!found) global_classes.push_back(scls);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_INTERFACE && peek_token().type == TokenType::TOKEN_CLASS) {
            advance(); // consume 'interface'
            auto cls = parse_class(true);
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                class_map[scls->name] = scls;
                bool found = false;
                for (auto& existing : global_classes) {
                    if (existing->name == scls->name) {
                        existing = scls;
                        found = true;
                        break;
                    }
                }
                if (!found) global_classes.push_back(scls);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_CLASS) {
            auto cls = parse_class();
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                class_map[scls->name] = scls;
                bool found = false;
                for (auto& existing : global_classes) {
                    if (existing->name == scls->name) {
                        existing = scls;
                        found = true;
                        break;
                    }
                }
                if (!found) global_classes.push_back(scls);
            }
            continue;
        }

        if (match(TokenType::TOKEN_TIMEUNIT)) {
            std::string t_unit = current.text;
            advance();
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                t_unit += current.text;
                advance();
            }
            std::string t_prec = "";
            if (match(TokenType::TOKEN_SLASH)) {
                t_prec = current.text;
                advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    t_prec += current.text;
                    advance();
                }
            }
            if (!validate_time_literal_str(t_unit)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_unit + "' in timeunit per IEEE 1800-2023 §3.14.2");
            }
            if (!t_prec.empty() && !validate_time_literal_str(t_prec)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeunit precision per IEEE 1800-2023 §3.14.2");
            }
            if (!global_timeunit_val.empty() && global_timeunit_val != t_unit) {
                throw std::runtime_error("[CAS-TIME] Repeated timeunit declaration '" + t_unit + "' differs from previous '" + global_timeunit_val + "' per IEEE 1800-2023 §3.14.2");
            }
            global_timeunit_val = t_unit;
            if (!t_prec.empty()) {
                if (!global_timeprec_val.empty() && global_timeprec_val != t_prec) {
                    throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + global_timeprec_val + "' per IEEE 1800-2023 §3.14.2");
                }
                global_timeprec_val = t_prec;
            }
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
            match(TokenType::TOKEN_SEMICOLON);
            continue;
        }
        if (match(TokenType::TOKEN_TIMEPRECISION)) {
            std::string t_prec = current.text;
            advance();
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                t_prec += current.text;
                advance();
            }
            if (!validate_time_literal_str(t_prec)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeprecision per IEEE 1800-2023 §3.14.2");
            }
            if (!global_timeprec_val.empty() && global_timeprec_val != t_prec) {
                throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + global_timeprec_val + "' per IEEE 1800-2023 §3.14.2");
            }
            global_timeprec_val = t_prec;
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
            match(TokenType::TOKEN_SEMICOLON);
            continue;
        }

        if (current.type == TokenType::TOKEN_COVERGROUP) {
            auto cg = parse_covergroup();
            if (cg) {
                std::shared_ptr<CovergroupNode> scg = std::move(cg);
                covergroup_map[scg->name] = scg;
                global_covergroups.push_back(scg);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_PROPERTY) {
            auto prop = parse_property();
            if (prop) {
                property_map[prop->name] = std::move(prop);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_SEQUENCE) {
            auto seq = parse_sequence();
            if (seq) {
                sequence_map[seq->name] = std::move(seq);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_PACKAGE) {
            auto pkg = parse_package();
            if (pkg) {
                global_packages[pkg->name] = pkg;
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_CONSTRAINT) {
            advance();
            if (match(TokenType::TOKEN_STATIC)) {}
            std::string class_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected class name in out-of-block constraint");
            expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after class name");
            std::string cname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected constraint name");
            ClassNode* target_cls = find_class(class_name);
            if (target_cls) {
                auto it_c = target_cls->constraint_map.find(cname);
                if (it_c != target_cls->constraint_map.end()) {
                    it_c->second->is_extern = false;
                }
            }
            expect(TokenType::TOKEN_LBRACE, "Expected '{' after constraint name");
            int cdepth = 1;
            while (cdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                if (current.type == TokenType::TOKEN_LBRACE) cdepth++;
                else if (current.type == TokenType::TOKEN_RBRACE) cdepth--;
                advance();
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_CONFIG) {
            auto cfg = parse_config();
            if (cfg) {
                global_configs[cfg->name] = cfg;
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_LET) {
            auto let_decl = parse_let_declaration();
            if (let_decl) {
                global_let_decls[let_decl->name] = let_decl;
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_IMPORT) {
            if (peek_token().type == TokenType::TOKEN_STRING) {
                auto dpi = parse_dpi_import();
                if (dpi) {
                    std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                    dpi_import_map[sdpi->sv_name] = sdpi;
                    global_dpi_imports.push_back(sdpi);
                }
            } else {
                advance(); // consume 'import'
                while (true) {
                    std::string pkg_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected package name in import");
                    expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after package name in import");
                    if (match(TokenType::TOKEN_STAR)) {
                        global_wildcard_imports.push_back(pkg_name);
                    } else {
                        std::string item_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected item name or '*' in import");
                        global_explicit_imports[item_name] = {pkg_name, item_name};
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after import declaration");
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_EXPORT) {
            auto exp = parse_dpi_export();
            if (exp) {
                std::shared_ptr<DpiExportNode> sexp = std::move(exp);
                dpi_export_map[sexp->c_name] = sexp;
                dpi_export_map[sexp->sv_name] = sexp;
                global_dpi_exports.push_back(sexp);
            }
            continue;
        }

        if (match(TokenType::TOKEN_TIMEUNIT)) {
            std::string t_unit = current.text;
            advance();
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                t_unit += current.text;
                advance();
            }
            std::string t_prec = "";
            if (match(TokenType::TOKEN_SLASH)) {
                t_prec = current.text;
                advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    t_prec += current.text;
                    advance();
                }
            }
            if (!validate_time_literal_str(t_unit)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_unit + "' in timeunit per IEEE 1800-2023 §3.14.2");
            }
            if (!t_prec.empty() && !validate_time_literal_str(t_prec)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeunit precision per IEEE 1800-2023 §3.14.2");
            }
            if (!global_timeunit_val.empty() && global_timeunit_val != t_unit) {
                throw std::runtime_error("[CAS-TIME] Repeated timeunit declaration '" + t_unit + "' differs from previous '" + global_timeunit_val + "' per IEEE 1800-2023 §3.14.2");
            }
            global_timeunit_val = t_unit;
            if (!t_prec.empty()) {
                if (!global_timeprec_val.empty() && global_timeprec_val != t_prec) {
                    throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + global_timeprec_val + "' per IEEE 1800-2023 §3.14.2");
                }
                global_timeprec_val = t_prec;
            }
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
            match(TokenType::TOKEN_SEMICOLON);
            continue;
        }
        if (match(TokenType::TOKEN_TIMEPRECISION)) {
            std::string t_prec = current.text;
            advance();
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                t_prec += current.text;
                advance();
            }
            if (!validate_time_literal_str(t_prec)) {
                throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeprecision per IEEE 1800-2023 §3.14.2");
            }
            if (!global_timeprec_val.empty() && global_timeprec_val != t_prec) {
                throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + global_timeprec_val + "' per IEEE 1800-2023 §3.14.2");
            }
            global_timeprec_val = t_prec;
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
            match(TokenType::TOKEN_SEMICOLON);
            continue;
        }

        if (current.type == TokenType::TOKEN_PRIMITIVE) {
            auto udp = parse_udp();
            if (udp) {
                global_udp_defs[udp->name] = udp;
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
            current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: severity system task '" + current.text + "' is not permitted in compilation unit scope per IEEE 1800-2023 section 20.10");
        }

        bool has_file_virt_qual = false;
        bool has_file_stat_qual = false;
        bool has_file_ext_qual = false;
        if (current.type == TokenType::TOKEN_VIRTUAL && peek_token().type != TokenType::TOKEN_CLASS && peek_token().type != TokenType::TOKEN_INTERFACE) {
            has_file_virt_qual = true;
            advance();
        }
        if (current.type == TokenType::TOKEN_STATIC) {
            has_file_stat_qual = true;
            advance();
        }
        if (current.type == TokenType::TOKEN_EXTERN) {
            has_file_ext_qual = true;
            advance();
        }

        if (match(TokenType::TOKEN_FUNCTION)) {
            auto fn = parse_function();
            if (fn) {
                if (fn->name.find("::") != std::string::npos) {
                    if (has_file_virt_qual || has_file_stat_qual || has_file_ext_qual || fn->is_static) {
                        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + fn->name + "'");
                    }
                    bind_out_of_body_function(std::move(fn));
                } else {
                    fn->compilation_unit_id = current_compilation_unit_id;
                    global_functions.push_back(std::move(fn));
                }
            }
            continue;
        }

        if (match(TokenType::TOKEN_TASK)) {
            auto t = parse_task();
            if (t) {
                if (t->name.find("::") != std::string::npos) {
                    if (has_file_virt_qual || has_file_stat_qual || has_file_ext_qual || t->is_static) {
                        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + t->name + "'");
                    }
                    bind_out_of_body_task(std::move(t));
                } else {
                    t->compilation_unit_id = current_compilation_unit_id;
                    global_tasks.push_back(std::move(t));
                }
            }
            continue;
        }

        bool is_cu_var = false;
        std::string cu_type = "";
        if (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "const" || current.text == "var")) {
            is_cu_var = true;
            advance();
        }
        if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_BIT ||
            current.type == TokenType::TOKEN_REG || current.type == TokenType::TOKEN_WIRE ||
            current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_REAL ||
            current.type == TokenType::TOKEN_SHORTREAL || current.type == TokenType::TOKEN_EVENT ||
            (current.type == TokenType::TOKEN_IDENTIFIER &&
             (current.text == "string" || current.text == "int" || current.text == "byte" ||
              current.text == "shortint" || current.text == "longint" || is_type_identifier(current.text)))) {
            TokenType nt = peek_token().type;
            if (nt == TokenType::TOKEN_IDENTIFIER || nt == TokenType::TOKEN_LBRACKET || is_cu_var) {
                is_cu_var = true;
                cu_type = current.text;
                advance();
            }
        }
        if (is_cu_var) {
            std::unique_ptr<ExpressionNode> cu_packed_msb = nullptr;
            std::unique_ptr<ExpressionNode> cu_packed_lsb = nullptr;
            if (match(TokenType::TOKEN_LBRACKET)) {
                cu_packed_msb = parse_expression();
                if (match(TokenType::TOKEN_COLON)) cu_packed_lsb = parse_expression();
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in range");
            }
            while (true) {
                std::string vname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected compilation unit variable identifier");
                bool is_assoc = false;
                std::string assoc_ktype = "";
                uint32_t assoc_kwidth = 0;
                bool is_dyn = false;
                bool is_q = false;
                std::unique_ptr<ExpressionNode> q_bound = nullptr;
                bool is_unpacked = false;
                std::vector<AstDimension> unpacked_dims;

                while (match(TokenType::TOKEN_LBRACKET)) {
                    if (match(TokenType::TOKEN_DOLLAR)) {
                        is_q = true;
                        if (match(TokenType::TOKEN_COLON)) {
                            q_bound = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                        continue;
                    } else if (match(TokenType::TOKEN_RBRACKET)) {
                        is_dyn = true;
                        continue;
                    } else if (is_assoc_key_token(current)) {
                        is_assoc = true;
                        parse_assoc_key_type(assoc_ktype, assoc_kwidth);
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in associative array dimension");
                        continue;
                    } else {
                        is_unpacked = true;
                        auto l = parse_expression();
                        std::unique_ptr<ExpressionNode> r = nullptr;
                        if (match(TokenType::TOKEN_COLON)) {
                            r = parse_expression();
                        }
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in unpacked dimension");
                        AstDimension ad;
                        ad.left_expr = std::move(l);
                        ad.right_expr = std::move(r);
                        unpacked_dims.push_back(std::move(ad));
                    }
                }

                std::unique_ptr<ExpressionNode> val_expr = nullptr;
                if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
                    val_expr = parse_expression();
                }
                if (cu_type == "event") {
                    global_events.push_back(vname);
                } else if (val_expr != nullptr && cu_type != "reg" && cu_type != "wire" && !is_assoc && !is_dyn && !is_q && !is_unpacked) {
                    ParameterDef pdef_cu(vname, val_expr->clone(), false, cu_type);
                    cu_parameters[current_compilation_unit_id].push_back(std::move(pdef_cu));
                    ParameterDef pdef(vname, std::move(val_expr), false, cu_type);
                    global_parameters.push_back(std::move(pdef));
                } else {
                    PortNode sig(vname, "internal", cu_packed_msb ? cu_packed_msb->clone() : nullptr, cu_packed_lsb ? cu_packed_lsb->clone() : nullptr, false, NetKind::VAR);
                    sig.type_name = cu_type;
                    sig.is_associative_array = is_assoc;
                    sig.assoc_key_type = assoc_ktype;
                    sig.assoc_key_width = assoc_kwidth;
                    sig.is_dynamic_array = is_dyn;
                    sig.is_queue = is_q;
                    sig.queue_bound_expr = std::move(q_bound);
                    sig.is_array = is_unpacked;
                    sig.unpacked_dimensions = std::move(unpacked_dims);
                    if (val_expr) sig.default_value = std::move(val_expr);
                    cu_signals[current_compilation_unit_id].push_back(sig.clone());
                    global_signals.push_back(std::move(sig));
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after compilation unit variable declaration");
            continue;
        }

        bool is_iface = false;
        bool is_prog = false;
        bool is_checker = false;

        if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "bind") {
            advance(); // consume 'bind'
            std::string target_scope = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected target scope in bind");
            while (match(TokenType::TOKEN_DOT) || match(TokenType::TOKEN_COLON_COLON)) {
                target_scope += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' or '::' in bind target");
            }
            if (match(TokenType::TOKEN_COLON)) {
                if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
            }
            std::string bound_module = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected module/program/interface to bind");
            std::vector<ParamOverride> bind_params;
            if (match(TokenType::TOKEN_HASH)) {
                expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in bind parameter overrides");
                while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                    if (match(TokenType::TOKEN_DOT)) {
                        std::string pname = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier after '.'");
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' in parameter override");
                        auto pexpr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' in parameter override");
                        bind_params.push_back({pname, std::move(pexpr)});
                    } else {
                        bind_params.push_back({"", parse_expression()});
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing bind parameter overrides");
            }
            std::string inst_name = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected instance identifier in bind");
            bool is_arr_inst = false;
            if (match(TokenType::TOKEN_LBRACKET)) {
                is_arr_inst = true;
                while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                match(TokenType::TOKEN_RBRACKET);
            }
            expect(TokenType::TOKEN_LPAREN, "Expected '(' in bind port connections");
            std::vector<PortConnection> conns;
            while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                if (match(TokenType::TOKEN_COMMA)) {
                    conns.push_back({"", nullptr});
                    continue;
                }
                if (match(TokenType::TOKEN_DOT)) {
                    if (match(TokenType::TOKEN_STAR)) {
                        conns.push_back({"*", nullptr});
                    } else {
                        std::string port_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected port name after '.'");
                        std::unique_ptr<ExpressionNode> expr = nullptr;
                        if (match(TokenType::TOKEN_LPAREN)) {
                            if (current.type != TokenType::TOKEN_RPAREN) {
                                expr = parse_expression();
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' after port connection");
                        }
                        conns.push_back({port_name, std::move(expr)});
                    }
                } else {
                    conns.push_back({"", parse_expression()});
                }
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing bind port connections");
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after bind directive");
            
            auto inst = std::make_unique<InstantiationNode>(bound_module, inst_name, false);
            inst->param_overrides = std::move(bind_params);
            inst->connections = std::move(conns);
            g_pending_binds[target_scope].push_back(std::move(inst));
            continue;
        }

        if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "checker") {
            is_checker = true;
            advance();
        } else if (current.type == TokenType::TOKEN_INTERFACE) {
            if (peek_token().type == TokenType::TOKEN_CLASS) {
                advance(); // consume 'interface'
                auto cls = parse_class(true);
                if (cls) {
                    std::shared_ptr<ClassNode> scls = std::move(cls);
                    class_map[scls->name] = scls;
                    global_classes.push_back(scls);
                }
                continue;
            }
            is_iface = true;
            advance();
        } else if (current.type == TokenType::TOKEN_PROGRAM) {
            is_prog = true;
            advance();
            if (current.type == TokenType::TOKEN_AUTOMATIC || current.type == TokenType::TOKEN_STATIC) {
                advance();
            }
        } else {
            expect(TokenType::TOKEN_MODULE, "Expected 'module', 'interface', 'program', 'package', 'config', 'primitive', 'parameter', or 'localparam' keyword");
        }
        auto mod = parse_module_header_and_ports(is_iface, is_prog);
        TokenType end_token = is_iface ? TokenType::TOKEN_ENDINTERFACE : (is_prog ? TokenType::TOKEN_ENDPROGRAM : TokenType::TOKEN_ENDMODULE);
        while (current.type != end_token && !(is_checker && current.type == TokenType::TOKEN_IDENTIFIER && current.text == "endchecker") && current.type != TokenType::TOKEN_EOF) {
            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "bind") {
                advance(); // consume 'bind'
                std::string target_scope = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected target scope in bind");
                while (match(TokenType::TOKEN_DOT) || match(TokenType::TOKEN_COLON_COLON)) {
                    target_scope += "." + current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' or '::' in bind target");
                }
                if (match(TokenType::TOKEN_COLON)) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                }
                std::string bound_module = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected module/program/interface to bind");
                std::vector<ParamOverride> bind_params;
                if (match(TokenType::TOKEN_HASH)) {
                    expect(TokenType::TOKEN_LPAREN, "Expected '(' after '#' in bind parameter overrides");
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        if (match(TokenType::TOKEN_DOT)) {
                            std::string pname = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected parameter identifier after '.'");
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' in parameter override");
                            auto pexpr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' in parameter override");
                            bind_params.push_back({pname, std::move(pexpr)});
                        } else {
                            bind_params.push_back({"", parse_expression()});
                        }
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing bind parameter overrides");
                }
                std::string inst_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected instance identifier in bind");
                expect(TokenType::TOKEN_LPAREN, "Expected '(' in bind port connections");
                std::vector<PortConnection> conns;
                while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                    if (match(TokenType::TOKEN_COMMA)) {
                        conns.push_back({"", nullptr});
                        continue;
                    }
                    if (match(TokenType::TOKEN_DOT)) {
                        if (match(TokenType::TOKEN_STAR)) {
                            conns.push_back({"*", nullptr});
                        } else {
                            std::string port_name = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected port name after '.'");
                            std::unique_ptr<ExpressionNode> expr = nullptr;
                            if (match(TokenType::TOKEN_LPAREN)) {
                                if (current.type != TokenType::TOKEN_RPAREN) {
                                    expr = parse_expression();
                                }
                                expect(TokenType::TOKEN_RPAREN, "Expected ')' after port connection");
                            }
                            conns.push_back({port_name, std::move(expr)});
                        }
                    } else {
                        conns.push_back({"", parse_expression()});
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_RPAREN, "Expected ')' closing bind port connections");
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after bind directive");
                
                auto inst = std::make_unique<InstantiationNode>(bound_module, inst_name, false);
                inst->param_overrides = std::move(bind_params);
                inst->connections = std::move(conns);
                g_pending_binds[target_scope].push_back(std::move(inst));
                continue;
            }
            if (match(TokenType::TOKEN_TIMEUNIT)) {
                std::string t_unit = current.text;
                advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    t_unit += current.text;
                    advance();
                }
                std::string t_prec = "";
                if (match(TokenType::TOKEN_SLASH)) {
                    t_prec = current.text;
                    advance();
                    if (current.type == TokenType::TOKEN_IDENTIFIER) {
                        t_prec += current.text;
                        advance();
                    }
                }
                if (!validate_time_literal_str(t_unit)) {
                    throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_unit + "' in timeunit per IEEE 1800-2023 §3.14.2");
                }
                if (!t_prec.empty() && !validate_time_literal_str(t_prec)) {
                    throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeunit precision per IEEE 1800-2023 §3.14.2");
                }
                if (!mod->timeunit_val.empty() && mod->timeunit_val != t_unit) {
                    throw std::runtime_error("[CAS-TIME] Repeated timeunit declaration '" + t_unit + "' differs from previous '" + mod->timeunit_val + "' per IEEE 1800-2023 §3.14.2");
                }
                mod->timeunit_val = t_unit;
                if (!t_prec.empty()) {
                    if (!mod->timeprecision_val.empty() && mod->timeprecision_val != t_prec) {
                        throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + mod->timeprecision_val + "' per IEEE 1800-2023 §3.14.2");
                    }
                    mod->timeprecision_val = t_prec;
                }
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
                match(TokenType::TOKEN_SEMICOLON);
                continue;
            }
            if (match(TokenType::TOKEN_TIMEPRECISION)) {
                std::string t_prec = current.text;
                advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    t_prec += current.text;
                    advance();
                }
                if (!validate_time_literal_str(t_prec)) {
                    throw std::runtime_error("[CAS-TIME] Invalid time literal '" + t_prec + "' in timeprecision per IEEE 1800-2023 §3.14.2");
                }
                if (!mod->timeprecision_val.empty() && mod->timeprecision_val != t_prec) {
                    throw std::runtime_error("[CAS-TIME] Repeated timeprecision declaration '" + t_prec + "' differs from previous '" + mod->timeprecision_val + "' per IEEE 1800-2023 §3.14.2");
                }
                mod->timeprecision_val = t_prec;
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
                match(TokenType::TOKEN_SEMICOLON);
                continue;
            }
            if (current.type == TokenType::TOKEN_LET) {
                auto let_decl = parse_let_declaration();
                if (let_decl) {
                    mod->let_decls.push_back(let_decl);
                    mod->let_decl_map[let_decl->name] = let_decl;
                }
                continue;
            }
            if (is_prog && (current.type == TokenType::TOKEN_MODULE || current.type == TokenType::TOKEN_INTERFACE || current.type == TokenType::TOKEN_PROGRAM)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: module, interface, or program declaration is illegal in program scope per IEEE 1800-2023 section 24.3");
            }
            if (current.type == TokenType::TOKEN_MODULE || (current.type == TokenType::TOKEN_INTERFACE && peek_token().type != TokenType::TOKEN_CLASS)) {
                // Nested module or interface declaration (IEEE 1800-2023 §23.4)
                advance();
                std::string nested_name = "";
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    nested_name = current.text;
                    advance();
                }
                std::string nested_tu = "", nested_tp = "";
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) advance();
                match(TokenType::TOKEN_SEMICOLON);
                int nest_depth = 1;
                while (nest_depth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_MODULE || (current.type == TokenType::TOKEN_INTERFACE && peek_token().type != TokenType::TOKEN_CLASS)) {
                        nest_depth++;
                    } else if (current.type == TokenType::TOKEN_ENDMODULE || current.type == TokenType::TOKEN_ENDINTERFACE) {
                        nest_depth--;
                        if (nest_depth == 0) {
                            advance();
                            break;
                        }
                    } else if (current.type == TokenType::TOKEN_TIMEUNIT) {
                        advance();
                        if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_NUMBER) {
                            nested_tu = current.text;
                            advance();
                            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                                nested_tu += current.text;
                                advance();
                            }
                            if (match(TokenType::TOKEN_SLASH)) {
                                if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_NUMBER) {
                                    nested_tp = current.text;
                                    advance();
                                    if (current.type == TokenType::TOKEN_IDENTIFIER) {
                                        nested_tp += current.text;
                                        advance();
                                    }
                                }
                            }
                            continue;
                        }
                    } else if (current.type == TokenType::TOKEN_TIMEPRECISION) {
                        advance();
                        if (current.type == TokenType::TOKEN_IDENTIFIER || current.type == TokenType::TOKEN_NUMBER) {
                            nested_tp = current.text;
                            advance();
                            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                                nested_tp += current.text;
                                advance();
                            }
                            continue;
                        }
                    }
                    advance();
                }
                if (!nested_name.empty()) {
                    mod->nested_timescales[nested_name] = {nested_tu, nested_tp};
                }
                if (match(TokenType::TOKEN_COLON)) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                }
                match(TokenType::TOKEN_SEMICOLON);
                continue;
            }
            if (current.type == TokenType::TOKEN_PROGRAM) {
                advance(); // consume 'program'
                std::string prog_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected program identifier");
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after program name");
                continue;
            }
            if (match(TokenType::TOKEN_ENDPROGRAM)) {
                if (match(TokenType::TOKEN_COLON)) {
                    if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                }
                match(TokenType::TOKEN_SEMICOLON);
                continue;
            }
            if (parse_module_modport_or_clocking(mod.get(), is_iface, is_prog)) continue;
            if (parse_module_decl_item(mod.get(), is_iface, is_prog)) continue;
            if (parse_module_inst_or_proc_item(mod.get(), is_prog)) continue;
            advance();
        }
        if (is_checker) {
            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "endchecker") {
                advance();
            } else {
                expect(TokenType::TOKEN_ENDMODULE, "Expected 'endchecker'");
            }
        } else if (is_iface) {
            expect(TokenType::TOKEN_ENDINTERFACE, "Expected 'endinterface'");
        } else if (is_prog) {
            expect(TokenType::TOKEN_ENDPROGRAM, "Expected 'endprogram'");
        } else {
            expect(TokenType::TOKEN_ENDMODULE, "Expected 'endmodule'");
        }
        if (match(TokenType::TOKEN_COLON)) {
            if (current.type == TokenType::TOKEN_IDENTIFIER) {
                if (!mod->name.empty() && current.text != mod->name) {
                    throw std::runtime_error("End label '" + current.text + "' does not match definition name '" + mod->name + "'");
                }
                advance();
            }
        }
        match(TokenType::TOKEN_SEMICOLON);

        for (const auto& exp : mod->dpi_exports) {
            bool found = false;
            if (!exp->is_task) {
                for (const auto& f : mod->functions) {
                    if (f->name == exp->sv_name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    for (const auto& f : global_functions) {
                        if (f->name == exp->sv_name) {
                            found = true;
                            break;
                        }
                    }
                }
            } else {
                for (const auto& t : mod->tasks) {
                    if (t->name == exp->sv_name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    for (const auto& t : global_tasks) {
                        if (t->name == exp->sv_name) {
                            found = true;
                            break;
                        }
                    }
                }
            }
            if (!found) {
                throw std::runtime_error("[DPI-FNF] Exported DPI-C routine '" + exp->sv_name + "' was not found in module scope '" + mod->name + "'");
            }
        }

        current_parsing_module = nullptr;
        modules.push_back(std::move(mod));
    }

    for (const auto& ft : forward_typedefs) {
        if (!resolved_typedefs.count(ft)) {
            throw std::runtime_error("missing forward typedef declaration, type_identifier '" + ft + "' does not resolve to a data type per IEEE 1800-2023 6.18");
        }
    }

    for (auto& m : modules) {
        auto it = g_pending_binds.find(m->name);
        if (it != g_pending_binds.end()) {
            for (auto& bi : it->second) {
                bool already = false;
                for (const auto& existing : m->instantiations) {
                    if (existing->instance_name == bi->instance_name) { already = true; break; }
                }
                if (!already) m->instantiations.push_back(bi->clone());
            }
        }
    }

    return modules;
}
std::string Parser::parse_skew_spec() {
    if (match(TokenType::TOKEN_HASH)) {
        if (current.type == TokenType::TOKEN_1STEP) {
            advance();
            return "1step";
        }
        if (current.type == TokenType::TOKEN_NUMBER) {
            std::string num = current.text;
            advance();
            if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "step") {
                advance();
                return num + "step";
            }
            return num;
        }
        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            std::string id = current.text;
            advance();
            if (id == "1step") return "1step";
            return id;
        }
    }
    return "";
}

static bool expr_has_side_effects(const ExpressionNode* expr) {
    if (!expr) return false;
    if (auto bo = dynamic_cast<const BinaryOpNode*>(expr)) {
        if (bo->op == "=" || bo->op == "+=" || bo->op == "-=" || bo->op == "*=" ||
            bo->op == "/=" || bo->op == "%=" || bo->op == "&=" || bo->op == "|=" ||
            bo->op == "^=" || bo->op == "<<=" || bo->op == ">>=" || bo->op == "<<<=" ||
            bo->op == ">>>=") {
            return true;
        }
        return expr_has_side_effects(bo->lhs.get()) || expr_has_side_effects(bo->rhs.get());
    }
    if (auto uo = dynamic_cast<const UnaryOpNode*>(expr)) {
        if (uo->op == "++" || uo->op == "--") return true;
        return expr_has_side_effects(uo->operand.get());
    }
    if (auto to = dynamic_cast<const TernaryOpNode*>(expr)) {
        return expr_has_side_effects(to->condition.get()) ||
               expr_has_side_effects(to->true_expr.get()) ||
               expr_has_side_effects(to->false_expr.get());
    }
    if (auto co = dynamic_cast<const ConcatNode*>(expr)) {
        for (const auto& el : co->elements) {
            if (expr_has_side_effects(el.get())) return true;
        }
    }
    if (auto uco = dynamic_cast<const UnpackedConcatNode*>(expr)) {
        for (const auto& el : uco->elements) {
            if (expr_has_side_effects(el.get())) return true;
        }
    }
    if (auto ro = dynamic_cast<const ReplicateNode*>(expr)) {
        return expr_has_side_effects(ro->count_expr.get()) || expr_has_side_effects(ro->target_expr.get());
    }
    if (auto iso = dynamic_cast<const IndexSelectNode*>(expr)) {
        return expr_has_side_effects(iso->msb_expr.get()) || expr_has_side_effects(iso->lsb_expr.get());
    }
    if (auto cast_n = dynamic_cast<const CastNode*>(expr)) {
        return expr_has_side_effects(cast_n->expr.get());
    }
    if (auto scast_n = dynamic_cast<const StaticCastExprNode*>(expr)) {
        return expr_has_side_effects(scast_n->expr.get());
    }
    if (auto fco = dynamic_cast<const FunctionCallNode*>(expr)) {
        for (const auto& a : fco->args) {
            if (expr_has_side_effects(a.get())) return true;
        }
    }
    return false;
}

static bool expr_references_identifier(const ExpressionNode* expr, const std::string& target_id) {
    if (!expr) return false;
    if (auto id = dynamic_cast<const IdentifierNode*>(expr)) {
        return id->name == target_id;
    }
    if (auto fco = dynamic_cast<const FunctionCallNode*>(expr)) {
        if (fco->func_name == target_id) return true;
        for (const auto& a : fco->args) {
            if (expr_references_identifier(a.get(), target_id)) return true;
        }
    }
    if (auto bo = dynamic_cast<const BinaryOpNode*>(expr)) {
        return expr_references_identifier(bo->lhs.get(), target_id) || expr_references_identifier(bo->rhs.get(), target_id);
    }
    if (auto uo = dynamic_cast<const UnaryOpNode*>(expr)) {
        return expr_references_identifier(uo->operand.get(), target_id);
    }
    if (auto to = dynamic_cast<const TernaryOpNode*>(expr)) {
        return expr_references_identifier(to->condition.get(), target_id) ||
               expr_references_identifier(to->true_expr.get(), target_id) ||
               expr_references_identifier(to->false_expr.get(), target_id);
    }
    if (auto co = dynamic_cast<const ConcatNode*>(expr)) {
        for (const auto& el : co->elements) {
            if (expr_references_identifier(el.get(), target_id)) return true;
        }
    }
    if (auto uco = dynamic_cast<const UnpackedConcatNode*>(expr)) {
        for (const auto& el : uco->elements) {
            if (expr_references_identifier(el.get(), target_id)) return true;
        }
    }
    return false;
}

std::shared_ptr<LetDeclNode> Parser::parse_let_declaration() {
    expect(TokenType::TOKEN_LET, "Expected 'let'");
    std::string name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after 'let'");

    if (current_parsing_module && current_parsing_module->let_decl_map.count(name)) {
        throw std::runtime_error("[CAS-DTINPCIL] Duplicate 'let' identifier '" + name + "' in same scope per IEEE 1800-2023 section 11.12");
    }
    if (current_parsing_package && current_parsing_package->let_decl_map.count(name)) {
        throw std::runtime_error("[CAS-DTINPCIL] Duplicate 'let' identifier '" + name + "' in same package per IEEE 1800-2023 section 11.12");
    }

    std::vector<LetPortItem> ports;
    if (match(TokenType::TOKEN_LPAREN)) {
        if (current.type != TokenType::TOKEN_RPAREN) {
            while (true) {
                ports.push_back(parse_let_port_item());
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing let formal argument list");
    }

    expect(TokenType::TOKEN_EQUAL, "Expected '=' in let declaration");
    auto body_expr = parse_expression();
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after let declaration");

    if (expr_has_side_effects(body_expr.get())) {
        throw std::runtime_error("[CAS-DTINPCIL] Side effects or state modifications are illegal inside 'let' expressions per IEEE 1800-2023 section 11.12");
    }

    if (expr_references_identifier(body_expr.get(), name)) {
        throw std::runtime_error("[CAS-DTINPCIL] Recursive let declaration or invocation is illegal per IEEE 1800-2023 section 11.12: '" + name + "'");
    }

    auto let_node = std::make_shared<LetDeclNode>(name, std::move(ports), std::move(body_expr));
    let_node->file = current.filename;
    let_node->line = current.line;
    return let_node;
}

LetPortItem Parser::parse_let_port_item() {
    bool is_typed = false;
    std::string data_type = "";
    uint32_t width = 32;
    bool is_signed = false;

    if (current.type == TokenType::TOKEN_UNTYPED) {
        advance();
        is_typed = false;
    } else if (current.type == TokenType::TOKEN_LOGIC ||
               current.type == TokenType::TOKEN_BIT ||
               current.type == TokenType::TOKEN_REG ||
               current.type == TokenType::TOKEN_INTEGER) {
        is_typed = true;
        data_type = current.text;
        if (current.type == TokenType::TOKEN_INTEGER) {
            width = 32;
            is_signed = true;
        } else {
            width = 1;
            is_signed = false;
        }
        advance();
        if (match(TokenType::TOKEN_LBRACKET)) {
            auto msb_e = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in port range");
            auto lsb_e = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
            if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                    width = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                }
            }
        }
    } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
        if (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint") {
            is_typed = true;
            data_type = current.text;
            is_signed = true;
            if (current.text == "byte") width = 8;
            else if (current.text == "shortint") width = 16;
            else if (current.text == "int") width = 32;
            else if (current.text == "longint") width = 64;
            advance();
        } else if (is_typedef(current.text)) {
            is_typed = true;
            data_type = current.text;
            advance();
        }
    }

    std::string port_name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected formal argument name in let declaration");

    std::unique_ptr<ExpressionNode> default_value = nullptr;
    if (match(TokenType::TOKEN_EQUAL)) {
        default_value = parse_expression();
    }

    return LetPortItem(port_name, is_typed, data_type, width, is_signed, std::move(default_value));
}

