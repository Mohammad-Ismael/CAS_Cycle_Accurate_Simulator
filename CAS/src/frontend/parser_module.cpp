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
                continue;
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
                continue;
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
                    continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
            }

            if (current.type == TokenType::TOKEN_CLASS) {
                auto cls = parse_class();
                if (cls) {
                    std::shared_ptr<ClassNode> scls = std::move(cls);
                    class_map[scls->name] = scls;
                    mod->class_map[scls->name] = scls.get();
                    mod->classes.push_back(scls);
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
                expect(TokenType::TOKEN_LBRACE, "Expected '{' after constraint name");
                int cdepth = 1;
                while (cdepth > 0 && current.type != TokenType::TOKEN_EOF) {
                    if (current.type == TokenType::TOKEN_LBRACE) cdepth++;
                    else if (current.type == TokenType::TOKEN_RBRACE) cdepth--;
                    advance();
                }
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                continue;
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
                    continue;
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
                continue;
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
                continue;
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
                continue;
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
                    continue;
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
                continue;
            }

            if (match(TokenType::TOKEN_ASSIGN)) {
                std::string assign_drive0 = "";
                std::string assign_drive1 = "";
                if (match(TokenType::TOKEN_LPAREN)) {
                    while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
                        if (current.text == "pull1") assign_drive1 = "Pu1";
                        else if (current.text == "pull0") assign_drive0 = "Pu0";
                        else if (current.text == "strong1") assign_drive1 = "St1";
                        else if (current.text == "strong0") assign_drive0 = "St0";
                        else if (current.text == "supply1") assign_drive1 = "Su1";
                        else if (current.text == "supply0") assign_drive0 = "Su0";
                        else if (current.text == "weak1") assign_drive1 = "We1";
                        else if (current.text == "weak0") assign_drive0 = "We0";
                        else if (current.text == "highz1") assign_drive1 = "HiZ";
                        else if (current.text == "highz0") assign_drive0 = "HiZ";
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
                                items.push_back(parse_expression());
                                if (match(TokenType::TOKEN_COMMA)) continue;
                                break;
                            }
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation items");
                            expect(TokenType::TOKEN_RBRACE, "Expected '}' closing streaming concatenation");
                            expect(TokenType::TOKEN_EQUAL, "Expected '=' in continuous assign statement");
                            auto rhs = parse_expression();
                            auto ca = std::make_unique<ContinuousAssignNode>("", std::move(rhs));
                            ca->stream_target = std::make_unique<StreamingConcatNode>(dir, std::move(slice_sz), std::move(items));
                            mod->continuous_assigns.push_back(std::move(ca));
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }

                        // Multi-target concatenation assignment: assign { a, b, ... } = rhs;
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
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in continuous assign statement");
                        auto rhs = parse_expression();
                        auto ca = std::make_unique<ContinuousAssignNode>("", std::move(rhs));
                        ca->concat_targets = std::move(concat_targets);
                        ca->concat_target_exprs = std::move(concat_target_exprs);
                        mod->continuous_assigns.push_back(std::move(ca));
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
                    std::string var_type = "";
                    for (const auto& s : mod->signals) {
                        if (s.name == target) {
                            var_type = s.type_name;
                            break;
                        }
                    }
                    if (!var_type.empty() && get_enum_typedef(var_type) != nullptr) {
                        if (dynamic_cast<NumberNode*>(rhs.get()) || dynamic_cast<BinaryOpNode*>(rhs.get())) {
                            throw std::runtime_error("Assigning numerical expression to enum variable '" + target + "' without explicit cast is illegal per IEEE 1800-2023 6.19.3/6.19.4");
                        }
                    }
                    auto ca = std::make_unique<ContinuousAssignNode>(target, std::move(rhs));
                    ca->drive0 = assign_drive0;
                    ca->drive1 = assign_drive1;
                    ca->target_index_expr = std::move(target_idx);
                    ca->member_name = member_name;
                    ca->has_member_select = has_mem_sel;
                    ca->is_part_select = is_part_sel;
                    ca->is_indexed_part_select = is_indexed_part_sel;
                    ca->is_plus_colon = is_plus_c;
                    ca->member_msb_expr = std::move(member_msb);
                    ca->member_lsb_expr = std::move(member_lsb);
                    mod->continuous_assigns.push_back(std::move(ca));
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after assign");
                continue;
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
                continue;
            }

            if (match(TokenType::TOKEN_GENERATE)) {
                while (current.type != TokenType::TOKEN_ENDGENERATE && current.type != TokenType::TOKEN_EOF) {
                    parse_generate_item(mod.get(), nullptr);
                }
                expect(TokenType::TOKEN_ENDGENERATE, "Expected 'endgenerate'");
                continue;
            }

            if (current.type == TokenType::TOKEN_FOR) {
                mod->generate_nodes.push_back(parse_generate_for(mod.get()));
                continue;
            }

            if (current.type == TokenType::TOKEN_IF) {
                mod->generate_nodes.push_back(parse_generate_if(mod.get()));
                continue;
            }

            if (current.type == TokenType::TOKEN_CASE) {
                mod->generate_nodes.push_back(parse_generate_case(mod.get()));
                continue;
            }

            if (current.type == TokenType::TOKEN_UNIQUE || current.type == TokenType::TOKEN_UNIQUE0 || current.type == TokenType::TOKEN_PRIORITY) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '" + current.text + "' modifier is not permitted outside procedural or generate block statements per IEEE 1800-2023 section 12.5");
            }

            if (match(TokenType::TOKEN_DEFPARAM)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: defparam statement is illegal in program scope per IEEE 1800-2023 section 24.3");
                }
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
                continue;
            }

            if (match(TokenType::TOKEN_ALIAS)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'alias' construct is not permitted in program scope per IEEE 1800-2023 section 24.3");
                }
                std::string cur_file = current.filename;
                size_t cur_line = current.line;
                std::vector<std::unique_ptr<ExpressionNode>> aliased_exprs;
                aliased_exprs.push_back(parse_net_lvalue());
                expect(TokenType::TOKEN_EQUAL, "Expected '=' in alias statement");
                aliased_exprs.push_back(parse_net_lvalue());
                while (match(TokenType::TOKEN_EQUAL)) {
                    aliased_exprs.push_back(parse_net_lvalue());
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after alias statement");
                mod->aliases.push_back(std::make_unique<AliasStatementNode>(std::move(aliased_exprs), cur_file, cur_line));
                continue;
            }

            bool is_builtin_gate = (current.type == TokenType::TOKEN_GATE_AND  || current.type == TokenType::TOKEN_GATE_OR   ||
                                    current.type == TokenType::TOKEN_GATE_XOR  || current.type == TokenType::TOKEN_GATE_NAND ||
                                    current.type == TokenType::TOKEN_GATE_NOR  || current.type == TokenType::TOKEN_GATE_XNOR ||
                                    current.type == TokenType::TOKEN_GATE_NOT  || current.type == TokenType::TOKEN_GATE_BUF   ||
                                    current.type == TokenType::TOKEN_GATE_BUFIF0 || current.type == TokenType::TOKEN_GATE_BUFIF1 ||
                                    current.type == TokenType::TOKEN_GATE_NOTIF0 || current.type == TokenType::TOKEN_GATE_NOTIF1 ||
                                    current.type == TokenType::TOKEN_OR);
            bool is_udp_inst = (current.type == TokenType::TOKEN_IDENTIFIER && Parser::global_udp_defs.find(current.text) != Parser::global_udp_defs.end());

            if (is_builtin_gate || is_udp_inst) {
                GateType gt = GateType::AND;
                std::string udp_type = "";
                if (is_udp_inst) {
                    gt = GateType::UDP;
                    udp_type = current.text;
                } else if (current.type == TokenType::TOKEN_GATE_OR || current.type == TokenType::TOKEN_OR) gt = GateType::OR;
                else if (current.type == TokenType::TOKEN_GATE_XOR) gt = GateType::XOR;
                else if (current.type == TokenType::TOKEN_GATE_NAND) gt = GateType::NAND;
                else if (current.type == TokenType::TOKEN_GATE_NOR) gt = GateType::NOR;
                else if (current.type == TokenType::TOKEN_GATE_XNOR) gt = GateType::XNOR;
                else if (current.type == TokenType::TOKEN_GATE_NOT) gt = GateType::NOT;
                else if (current.type == TokenType::TOKEN_GATE_BUF) gt = GateType::BUF;
                else if (current.type == TokenType::TOKEN_GATE_BUFIF0) gt = GateType::BUFIF0;
                else if (current.type == TokenType::TOKEN_GATE_BUFIF1) gt = GateType::BUFIF1;
                else if (current.type == TokenType::TOKEN_GATE_NOTIF0) gt = GateType::NOTIF0;
                else if (current.type == TokenType::TOKEN_GATE_NOTIF1) gt = GateType::NOTIF1;
                advance();

                // Optional gate delay: #delay or #(delay) or #(d1, d2)
                if (match(TokenType::TOKEN_HASH)) {
                    if (match(TokenType::TOKEN_LPAREN)) {
                        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing gate delay");
                    } else {
                        parse_expression();
                    }
                }

                while (true) {
                    std::string inst_name = "";
                    if (current.type == TokenType::TOKEN_IDENTIFIER) {
                        inst_name = current.text;
                        advance();
                    } else {
                        inst_name = "gate_" + std::to_string(mod->gates.size());
                    }

                    if (match(TokenType::TOKEN_LBRACKET)) {
                        while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in gate instance array range");
                    }

                    expect(TokenType::TOKEN_LPAREN, "Expected '(' in gate instance");
                    std::vector<std::unique_ptr<ExpressionNode>> all_exprs;
                    while (true) {
                        all_exprs.push_back(parse_expression());
                        if (match(TokenType::TOKEN_COMMA)) continue;
                        break;
                    }
                    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing gate instance");

                    if (gt == GateType::BUF || gt == GateType::NOT) {
                        if (all_exprs.size() >= 2) {
                            auto in_expr = std::move(all_exprs.back());
                            all_exprs.pop_back();
                            for (size_t gi = 0; gi < all_exprs.size(); ++gi) {
                                std::vector<std::unique_ptr<ExpressionNode>> ins;
                                ins.push_back(in_expr->clone());
                                std::string g_name = (all_exprs.size() == 1) ? inst_name : (inst_name + "_" + std::to_string(gi));
                                auto gate = std::make_unique<GatePrimitiveNode>(gt, std::move(all_exprs[gi]), std::move(ins), g_name, udp_type);
                                mod->gates.push_back(std::move(gate));
                            }
                        }
                    } else {
                        if (!all_exprs.empty()) {
                            auto out_expr = std::move(all_exprs.front());
                            all_exprs.erase(all_exprs.begin());
                            auto gate = std::make_unique<GatePrimitiveNode>(gt, std::move(out_expr), std::move(all_exprs), inst_name, udp_type);
                            mod->gates.push_back(std::move(gate));
                        }
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after gate instance");
                continue;
            }

            if (current.type == TokenType::TOKEN_SPECIFY) {
                if (mod->is_interface) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside interface per IEEE 1800-2023 section 32");
                }
                if (mod->is_program) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside program per IEEE 1800-2023 section 32");
                }
                advance(); // consume 'specify'
                while (current.type != TokenType::TOKEN_ENDSPECIFY && current.type != TokenType::TOKEN_EOF) {
                    std::unique_ptr<ExpressionNode> cond_expr = nullptr;
                    if (match(TokenType::TOKEN_IF)) {
                        expect(TokenType::TOKEN_LPAREN, "Expected '(' after 'if' in specify block");
                        cond_expr = parse_expression();
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' after condition in specify block");
                    } else if (match(TokenType::TOKEN_IFNONE)) {
                        // ifnone path
                    }

                    if (match(TokenType::TOKEN_LPAREN)) {
                        std::vector<std::string> sources;
                        while (true) {
                            sources.push_back(current.text);
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected source terminal in path declaration");
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }

                        bool is_full_conn = false;
                        if (match(TokenType::TOKEN_FAT_ARROW)) {
                            is_full_conn = false;
                        } else if (match(TokenType::TOKEN_STAR_ARROW)) {
                            is_full_conn = true;
                        } else {
                            expect(TokenType::TOKEN_FAT_ARROW, "Expected '=>' or '*>' in path declaration");
                        }

                        std::vector<std::string> dests;
                        while (true) {
                            dests.push_back(current.text);
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected destination terminal in path declaration");
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing path terminals");
                        expect(TokenType::TOKEN_EQUAL, "Expected '=' in path delay assignment");

                        std::unique_ptr<ExpressionNode> delay_expr = nullptr;
                        if (match(TokenType::TOKEN_LPAREN)) {
                            delay_expr = parse_expression();
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing delay value");
                        } else {
                            delay_expr = parse_expression();
                        }
                        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after path delay declaration");

                        auto path_node = std::make_shared<PathDelayNode>();
                        path_node->sources = std::move(sources);
                        path_node->destinations = std::move(dests);
                        path_node->is_full_connection = is_full_conn;
                        path_node->cond_expr = std::move(cond_expr);
                        path_node->delay_expr = std::move(delay_expr);
                        mod->path_delays.push_back(path_node);
                    } else if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
                               current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
                        auto parse_tc_event = [&]() -> TimingCheckEvent {
                            TimingCheckEvent ev;
                            if (match(TokenType::TOKEN_POSEDGE)) {
                                ev.edge = TimingCheckEdge::POSEDGE;
                            } else if (match(TokenType::TOKEN_NEGEDGE)) {
                                ev.edge = TimingCheckEdge::NEGEDGE;
                            } else {
                                ev.edge = TimingCheckEdge::ANY;
                            }
                            std::string sig = current.text;
                            expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in timing check event");
                            while (match(TokenType::TOKEN_DOT)) {
                                sig += "." + current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in timing check event");
                            }
                            ev.signal_name = sig;
                            return ev;
                        };

                        if (match(TokenType::TOKEN_SYS_SETUP)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::SETUP;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $setup");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $setup");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $setup");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $setup");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $setup");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $setup");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_HOLD)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::HOLD;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $hold");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $hold");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $hold");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $hold");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $hold");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $hold");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_WIDTH)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::WIDTH;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $width");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $width");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->threshold_expr = parse_expression();
                                if (match(TokenType::TOKEN_COMMA)) {
                                    tc->notifier_name = current.text;
                                    expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $width");
                                }
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $width");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $width");
                            mod->timing_checks.push_back(tc);
                        } else if (match(TokenType::TOKEN_SYS_RECOVERY)) {
                            auto tc = std::make_shared<TimingCheckNode>();
                            tc->type = TimingCheckType::RECOVERY;
                            tc->file = current.filename;
                            tc->line = current.line;
                            expect(TokenType::TOKEN_LPAREN, "Expected '(' after $recovery");
                            tc->ref_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after reference event in $recovery");
                            tc->data_event = parse_tc_event();
                            expect(TokenType::TOKEN_COMMA, "Expected ',' after data event in $recovery");
                            tc->limit_expr = parse_expression();
                            if (match(TokenType::TOKEN_COMMA)) {
                                tc->notifier_name = current.text;
                                expect(TokenType::TOKEN_IDENTIFIER, "Expected notifier identifier in $recovery");
                            }
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing $recovery");
                            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after $recovery");
                            mod->timing_checks.push_back(tc);
                        }
                    } else {
                        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDSPECIFY && current.type != TokenType::TOKEN_EOF) {
                            advance();
                        }
                        match(TokenType::TOKEN_SEMICOLON);
                    }
                }
                expect(TokenType::TOKEN_ENDSPECIFY, "Expected 'endspecify'");
                continue;
            }

            if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
                current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: timing check system task '" + current.text + "' is not permitted outside specify block per IEEE 1800-2023 section 31.8 & 32.7");
            }

            bool is_virt = false;
            bool is_stat = false;
            bool is_ext = false;
            if (match(TokenType::TOKEN_VIRTUAL)) is_virt = true;
            if (match(TokenType::TOKEN_STATIC)) is_stat = true;
            if (match(TokenType::TOKEN_EXTERN)) is_ext = true;
            // Function declaration parsed by parser_function.cpp
            if (match(TokenType::TOKEN_FUNCTION)) {
                auto fn = parse_function();
                if (fn) {
                    if (fn->name.find("::") != std::string::npos) {
                        if (is_virt || is_stat || is_ext || fn->is_static) {
                            throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + fn->name + "'");
                        }
                        bind_out_of_body_function(std::move(fn));
                    } else {
                        fn->is_virtual = is_virt;
                        if (is_stat) fn->is_static = true;
                        mod->functions.push_back(std::move(fn));
                    }
                }
                continue;
            }

            if (match(TokenType::TOKEN_TASK)) {
                auto t = parse_task();
                if (t) {
                    if (t->name.find("::") != std::string::npos) {
                        if (is_virt || is_stat || is_ext || t->is_static) {
                            throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + t->name + "'");
                        }
                        bind_out_of_body_task(std::move(t));
                    } else {
                        t->is_virtual = is_virt;
                        if (is_stat) t->is_static = true;
                        mod->tasks.push_back(std::move(t));
                    }
                }
                continue;
            }

            if (current.type == TokenType::TOKEN_IMPORT) {
                if (peek_token().type == TokenType::TOKEN_STRING) {
                    auto dpi = parse_dpi_import();
                    if (dpi) {
                        std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                        mod->dpi_imports.push_back(sdpi);
                        mod->dpi_import_map[sdpi->sv_name] = sdpi.get();
                    }
                } else {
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
                continue;
            }

            if (current.type == TokenType::TOKEN_EXPORT) {
                auto exp = parse_dpi_export();
                if (exp) {
                    std::shared_ptr<DpiExportNode> sexp = std::move(exp);
                    mod->dpi_exports.push_back(sexp);
                    mod->dpi_export_map[sexp->c_name] = sexp.get();
                    mod->dpi_export_map[sexp->sv_name] = sexp.get();
                    dpi_export_map[sexp->c_name] = sexp;
                    dpi_export_map[sexp->sv_name] = sexp;
                }
                continue;
            }

            if (match(TokenType::TOKEN_INITIAL)) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (match(TokenType::TOKEN_FINAL)) {
                in_final_procedure = true;
                auto proc = std::make_unique<ProcessNode>(ProcessType::FINAL);
                proc->body = parse_statement_or_block();
                in_final_procedure = false;
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (match(TokenType::TOKEN_ALWAYS_COMB)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                proc->is_always_comb = true;
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (match(TokenType::TOKEN_ALWAYS_LATCH)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                proc->is_always_latch = true;
                proc->body = parse_statement_or_block();
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (match(TokenType::TOKEN_ALWAYS_FF)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                auto proc = parse_always_ff();
                proc->is_always_ff = true;
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (match(TokenType::TOKEN_ALWAYS)) {
                if (is_prog) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: always blocks are prohibited inside program blocks per IEEE 1800-2023 section 24.3");
                }
                if (current.type == TokenType::TOKEN_AT) {
                    advance();
                    if (match(TokenType::TOKEN_STAR)) {
                        auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                        proc->body = parse_statement_or_block();
                        mod->processes.push_back(std::move(proc));
                        continue;
                    }
                    if (match(TokenType::TOKEN_LPAREN)) {
                        if (match(TokenType::TOKEN_STAR)) {
                            expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                            auto proc = std::make_unique<ProcessNode>(ProcessType::COMBINATIONAL);
                            proc->body = parse_statement_or_block();
                            mod->processes.push_back(std::move(proc));
                            continue;
                        }
                        auto proc = std::make_unique<ProcessNode>(ProcessType::SEQUENTIAL);
                        while (true) {
                            EdgeType edge = EdgeType::LEVEL;
                            bool is_edge_kw = false;
                            if (match(TokenType::TOKEN_POSEDGE)) edge = EdgeType::POSEDGE;
                            else if (match(TokenType::TOKEN_NEGEDGE)) edge = EdgeType::NEGEDGE;
                            else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "edge") {
                                advance();
                                is_edge_kw = true;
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
                            if (is_edge_kw) {
                                proc->sensitivity_list.push_back({EdgeType::POSEDGE, sig});
                                proc->sensitivity_list.push_back({EdgeType::NEGEDGE, sig});
                            } else {
                                proc->sensitivity_list.push_back({edge, sig});
                            }

                            if (match(TokenType::TOKEN_OR) || match(TokenType::TOKEN_GATE_OR) || match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
                        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing sensitivity list");
                        proc->body = parse_statement_or_block();
                        mod->processes.push_back(std::move(proc));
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
                        mod->processes.push_back(std::move(proc));
                    }
                } else {
                    auto proc = std::make_unique<ProcessNode>(ProcessType::ALWAYS);
                    proc->body = parse_statement_or_block();
                    mod->processes.push_back(std::move(proc));
                }
                continue;
            }

            if (match(TokenType::TOKEN_SEMICOLON)) continue;

            if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
                current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO ||
                (current.type == TokenType::TOKEN_IDENTIFIER && current.text.size() > 1 && current.text[0] == '$')) {
                auto proc = std::make_unique<ProcessNode>(ProcessType::INITIAL);
                proc->body.push_back(parse_statement());
                mod->processes.push_back(std::move(proc));
                continue;
            }

            if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
                auto asrt = parse_assert_property("");
                if (asrt) {
                    mod->assertions.push_back(std::move(asrt));
                }
                continue;
            }

            if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_COLON) {
                std::string label = current.text;
                advance(); // ident
                advance(); // colon
                if (current.type == TokenType::TOKEN_ASSERT || current.type == TokenType::TOKEN_ASSUME || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "cover")) {
                    auto asrt = parse_assert_property(label);
                    if (asrt) {
                        mod->assertions.push_back(std::move(asrt));
                    }
                    continue;
                }
            }

            if (current.type == TokenType::TOKEN_CLOCKING || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "clocking")) {
                advance();
                if (current.type == TokenType::TOKEN_DEFAULT) advance();
                if (current.type == TokenType::TOKEN_IDENTIFIER) advance();
                while (current.type != TokenType::TOKEN_ENDCLOCKING && current.type != TokenType::TOKEN_EOF) advance();
                if (match(TokenType::TOKEN_ENDCLOCKING)) {}
                continue;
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
                                    mod->instantiations.push_back(std::move(inst));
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
                            mod->instantiations.push_back(std::move(inst));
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

                    if (is_prog) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: module, interface, or program instantiation '" + iname + "' is illegal in program scope per IEEE 1800-2023 section 24.3");
                    }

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
                                mod->instantiations.push_back(std::move(inst));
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
                                    mod->instantiations.push_back(std::move(inst));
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
                        mod->instantiations.push_back(std::move(inst));
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after instance");
                    break;
                }
                continue;
            }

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

