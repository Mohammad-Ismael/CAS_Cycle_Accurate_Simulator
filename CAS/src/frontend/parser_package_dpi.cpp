#include "../../include/frontend/parser.hpp"
#include "parser_internal.hpp"
#include <functional>
#include <stdexcept>

std::shared_ptr<UdpDefinitionNode> Parser::parse_udp() {
    expect(TokenType::TOKEN_PRIMITIVE, "Expected 'primitive'");
    auto udp = std::make_shared<UdpDefinitionNode>();
    udp->name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected primitive name");
    expect(TokenType::TOKEN_LPAREN, "Expected '(' after primitive name");

    // Check if ANSI style or non-ANSI port list
    if (current.type == TokenType::TOKEN_OUTPUT) {
        // ANSI style: output [reg] out, input a, b, c
        advance();
        if (current.type == TokenType::TOKEN_REG || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "reg")) {
            advance();
            udp->is_sequential = true;
        }
        udp->output_port = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected output port name");

        while (match(TokenType::TOKEN_COMMA)) {
            if (current.type == TokenType::TOKEN_INPUT) {
                advance();
            }
            while (true) {
                udp->input_ports.push_back(current.text);
                expect(TokenType::TOKEN_IDENTIFIER, "Expected input port name");
                if (match(TokenType::TOKEN_COMMA)) {
                    if (current.type == TokenType::TOKEN_INPUT) {
                        advance();
                        continue;
                    }
                    continue;
                }
                break;
            }
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing primitive port list");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after primitive header");
    } else {
        // Non-ANSI style: out, a, b, c
        std::vector<std::string> ports;
        while (current.type != TokenType::TOKEN_RPAREN && current.type != TokenType::TOKEN_EOF) {
            ports.push_back(current.text);
            expect(TokenType::TOKEN_IDENTIFIER, "Expected port name in primitive");
            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
        expect(TokenType::TOKEN_RPAREN, "Expected ')' closing primitive port list");
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after primitive header");

        if (!ports.empty()) {
            udp->output_port = ports[0];
            for (size_t i = 1; i < ports.size(); ++i) {
                udp->input_ports.push_back(ports[i]);
            }
        }

        // Parse declarations before 'table'
        while (current.type != TokenType::TOKEN_TABLE && current.type != TokenType::TOKEN_EOF) {
            if (match(TokenType::TOKEN_OUTPUT)) {
                if (current.type == TokenType::TOKEN_REG || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "reg")) {
                    advance();
                    udp->is_sequential = true;
                }
                udp->output_port = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected output port identifier");
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after output declaration");
            } else if (match(TokenType::TOKEN_INPUT)) {
                while (true) {
                    std::string in_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected input port identifier");
                    if (ports.empty()) udp->input_ports.push_back(in_name);
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after input declaration");
            } else if (match(TokenType::TOKEN_REG)) {
                udp->is_sequential = true;
                advance(); // port name
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after reg declaration");
            } else if (match(TokenType::TOKEN_INITIAL)) {
                while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                    advance();
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after initial statement");
            } else {
                break;
            }
        }
    }

    if (match(TokenType::TOKEN_INITIAL)) {
        while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
            advance();
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after initial statement");
    }

    expect(TokenType::TOKEN_TABLE, "Expected 'table' in primitive");
    while (current.type != TokenType::TOKEN_ENDTABLE && current.type != TokenType::TOKEN_EOF) {
        UdpTableRow row;
        while (current.type != TokenType::TOKEN_COLON && current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDTABLE && current.type != TokenType::TOKEN_EOF) {
            for (char ch : current.text) {
                if (!std::isspace(ch)) {
                    row.inputs.push_back(ch);
                }
            }
            advance();
        }
        expect(TokenType::TOKEN_COLON, "Expected ':' in UDP table row");
        char out_char = 'x';
        if (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_COLON && current.type != TokenType::TOKEN_ENDTABLE) {
            if (!current.text.empty()) out_char = current.text[0];
            advance();
        }
        if (match(TokenType::TOKEN_COLON)) {
            udp->is_sequential = true;
            char next_char = 'x';
            if (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_ENDTABLE) {
                if (!current.text.empty()) next_char = current.text[0];
                advance();
            }
            row.output = next_char;
        } else {
            row.output = out_char;
        }
        expect(TokenType::TOKEN_SEMICOLON, "Expected ';' at end of table row");
        udp->table.push_back(std::move(row));
    }
    expect(TokenType::TOKEN_ENDTABLE, "Expected 'endtable'");
    expect(TokenType::TOKEN_ENDPRIMITIVE, "Expected 'endprimitive'");
    if (match(TokenType::TOKEN_COLON)) {
        expect(TokenType::TOKEN_IDENTIFIER, "Expected primitive name after ':'");
    }

    return udp;
}

std::unique_ptr<DpiImportNode> Parser::parse_dpi_import() {
    expect(TokenType::TOKEN_IMPORT, "Expected 'import'");
    if (current.type != TokenType::TOKEN_STRING || (current.text != "DPI-C" && current.text != "DPI")) {
        throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
            ": error: Expected '\"DPI-C\"' or '\"DPI\"' in DPI import (found: '" + current.text + "')");
    }
    advance();

    auto dpi_node = std::make_unique<DpiImportNode>();

    while (current.type == TokenType::TOKEN_PURE || current.type == TokenType::TOKEN_CONTEXT) {
        if (current.type == TokenType::TOKEN_PURE) {
            dpi_node->is_pure = true;
            advance();
        } else if (current.type == TokenType::TOKEN_CONTEXT) {
            dpi_node->is_context = true;
            advance();
        }
    }

    std::string explicit_c_name = "";
    if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_EQUAL) {
        explicit_c_name = current.text;
        advance();
        expect(TokenType::TOKEN_EQUAL, "Expected '=' after foreign C identifier in DPI import");
    }

    if (current.type == TokenType::TOKEN_FUNCTION) {
        dpi_node->is_task = false;
        advance();

        uint32_t ret_w = 32;
        bool ret_signed = true;
        std::string ret_type = "int";

        if (current.type == TokenType::TOKEN_VOID || current.text == "void") {
            ret_type = "void";
            ret_w = 0;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_CHANDLE || current.text == "chandle") {
            ret_type = "chandle";
            ret_w = 64;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "integer")) {
            ret_type = "integer";
            ret_w = 32;
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int") {
            ret_type = "int";
            ret_w = 32;
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "byte") {
            ret_type = "byte";
            ret_w = 8;
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortint") {
            ret_type = "shortint";
            ret_w = 16;
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "longint") {
            ret_type = "longint";
            ret_w = 64;
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || current.text == "reg") {
            ret_type = (current.text == "reg") ? "logic" : current.text;
            ret_w = 1;
            ret_signed = false;
            advance();
        } else if (current.text == "time") {
            ret_type = "time";
            ret_w = 64;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_REAL || current.text == "real") {
            ret_type = "real";
            ret_w = 64;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_SHORTREAL || current.text == "shortreal") {
            ret_type = "shortreal";
            ret_w = 32;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_STRING || current.text == "string") {
            ret_type = "string";
            ret_w = 64;
            ret_signed = false;
            advance();
        } else if (current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type != TokenType::TOKEN_LPAREN) {
            ret_type = current.text;
            ret_w = 32;
            advance();
        }

        if (current.type == TokenType::TOKEN_SIGNED || current.text == "signed") {
            ret_signed = true;
            advance();
        } else if (current.type == TokenType::TOKEN_UNSIGNED || current.text == "unsigned") {
            ret_signed = false;
            advance();
        }

        if (match(TokenType::TOKEN_LBRACKET)) {
            auto msb_e = parse_expression();
            expect(TokenType::TOKEN_COLON, "Expected ':' in return type range");
            auto lsb_e = parse_expression();
            expect(TokenType::TOKEN_RBRACKET, "Expected ']' in return type range");
            try {
                uint64_t m = eval_const_expr(msb_e.get());
                uint64_t l = eval_const_expr(lsb_e.get());
                ret_w = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
            } catch (...) {
                if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                    if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                        ret_w = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                    }
                }
            }
        }

        dpi_node->return_type = ret_type;
        dpi_node->return_width = ret_w;
        dpi_node->return_signed = ret_signed;

        if (explicit_c_name.empty() && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_EQUAL) {
            explicit_c_name = current.text;
            advance();
            expect(TokenType::TOKEN_EQUAL, "Expected '=' after foreign C identifier in DPI import");
        }

        std::string fname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected function identifier in DPI import");
        dpi_node->sv_name = fname;
    } else if (current.type == TokenType::TOKEN_TASK) {
        dpi_node->is_task = true;
        dpi_node->return_type = "void";
        dpi_node->return_width = 0;
        advance();

        if (explicit_c_name.empty() && current.type == TokenType::TOKEN_IDENTIFIER && peek_token().type == TokenType::TOKEN_EQUAL) {
            explicit_c_name = current.text;
            advance();
            expect(TokenType::TOKEN_EQUAL, "Expected '=' after foreign C identifier in DPI import");
        }

        std::string tname = current.text;
        expect(TokenType::TOKEN_IDENTIFIER, "Expected task identifier in DPI import");
        dpi_node->sv_name = tname;
    } else {
        throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
            ": error: Expected 'function' or 'task' in DPI import declaration");
    }

    dpi_node->c_name = explicit_c_name.empty() ? dpi_node->sv_name : explicit_c_name;

    expect(TokenType::TOKEN_LPAREN, "Expected '(' in DPI import port list");
    if (current.type != TokenType::TOKEN_RPAREN) {
        while (true) {
            std::string pdir = "input";
            if (current.type == TokenType::TOKEN_INPUT) { pdir = "input"; advance(); }
            else if (current.type == TokenType::TOKEN_OUTPUT) { pdir = "output"; advance(); }
            else if (current.type == TokenType::TOKEN_INOUT) { pdir = "inout"; advance(); }

            std::string ptype = "logic";
            uint32_t pw = 32;
            bool psigned = false;
            bool has_packed_range = false;

            if (current.type == TokenType::TOKEN_CHANDLE || current.text == "chandle") {
                ptype = "chandle";
                pw = 64;
                psigned = false;
                advance();
            } else if (current.type == TokenType::TOKEN_INTEGER || (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "integer")) {
                ptype = "integer";
                pw = 32;
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "int") {
                ptype = "int";
                pw = 32;
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "byte") {
                ptype = "byte";
                pw = 8;
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "shortint") {
                ptype = "shortint";
                pw = 16;
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER && current.text == "longint") {
                ptype = "longint";
                pw = 64;
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_BIT || current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_REG || current.text == "reg") {
                ptype = (current.text == "reg") ? "logic" : current.text;
                pw = 1;
                psigned = false;
                advance();
            } else if (current.text == "time") {
                ptype = "time";
                pw = 64;
                psigned = false;
                advance();
            } else if (current.type == TokenType::TOKEN_REAL || current.text == "real") {
                ptype = "real";
                pw = 64;
                psigned = false;
                advance();
            } else if (current.type == TokenType::TOKEN_SHORTREAL || current.text == "shortreal") {
                ptype = "shortreal";
                pw = 32;
                psigned = false;
                advance();
            } else if (current.type == TokenType::TOKEN_STRING || current.text == "string") {
                ptype = "string";
                pw = 64;
                psigned = false;
                advance();
            } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
                bool is_custom_type = false;
                if (simple_typedef_map.find(current.text) != simple_typedef_map.end() ||
                    struct_typedef_map.find(current.text) != struct_typedef_map.end() ||
                    unpacked_array_typedef_map.find(current.text) != unpacked_array_typedef_map.end() ||
                    typedef_map.find(current.text) != typedef_map.end()) {
                    is_custom_type = true;
                } else if (peek_token().type == TokenType::TOKEN_IDENTIFIER) {
                    is_custom_type = true;
                } else if (peek_token().type == TokenType::TOKEN_LBRACKET) {
                    size_t n = 1;
                    while (peek_token_n(n).type == TokenType::TOKEN_LBRACKET) {
                        n++;
                        while (peek_token_n(n).type != TokenType::TOKEN_RBRACKET && peek_token_n(n).type != TokenType::TOKEN_EOF) {
                            n++;
                        }
                        if (peek_token_n(n).type == TokenType::TOKEN_RBRACKET) {
                            n++;
                        }
                    }
                    if (peek_token_n(n).type == TokenType::TOKEN_IDENTIFIER) {
                        is_custom_type = true;
                    }
                }

                if (is_custom_type) {
                    ptype = current.text;
                    if (simple_typedef_map.find(current.text) != simple_typedef_map.end()) {
                        pw = simple_typedef_map[current.text].width;
                        psigned = simple_typedef_map[current.text].is_signed;
                        if (!simple_typedef_map[current.text].base_type.empty()) {
                            ptype = simple_typedef_map[current.text].base_type;
                        }
                    } else if (auto st = get_struct_typedef(current.text)) {
                        pw = st->total_width;
                        psigned = st->is_signed;
                        if (st->is_packed) {
                            has_packed_range = true;
                            bool all_2state = true;
                            for (const auto& m : st->members) {
                                if (m.type_name != "bit" && m.type_name != "byte" && m.type_name != "shortint" && m.type_name != "int" && m.type_name != "longint") {
                                    all_2state = false;
                                    break;
                                }
                            }
                            ptype = all_2state ? "bit" : "logic";
                        }
                    } else {
                        pw = 32;
                    }
                    const auto* vdm = find_type_dim_metadata(current.text);
                    if (vdm) {
                        for (const auto& d : vdm->dimensions) {
                            if (!d.is_unpacked) {
                                has_packed_range = true;
                                break;
                            }
                        }
                    }
                    advance();
                }
            }

            if (current.type == TokenType::TOKEN_SIGNED || current.text == "signed") {
                psigned = true;
                advance();
            } else if (current.type == TokenType::TOKEN_UNSIGNED || current.text == "unsigned") {
                psigned = false;
                advance();
            }

            bool is_open_array = false;
            if (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_RBRACKET)) {
                    is_open_array = true;
                } else {
                    has_packed_range = true;
                    auto msb_e = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb_e = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
                        try {
                            uint64_t m = eval_const_expr(msb_e.get());
                            uint64_t l = eval_const_expr(lsb_e.get());
                            pw = (m >= l) ? (uint32_t)(m - l + 1) : (uint32_t)(l - m + 1);
                        } catch (...) {
                            if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                                if (auto nl = dynamic_cast<NumberNode*>(lsb_e.get())) {
                                    pw = (nm->aval >= nl->aval) ? (uint32_t)(nm->aval - nl->aval + 1) : (uint32_t)(nl->aval - nm->aval + 1);
                                }
                            }
                        }
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
                        try {
                            pw = (uint32_t)eval_const_expr(msb_e.get());
                        } catch (...) {
                            if (auto nm = dynamic_cast<NumberNode*>(msb_e.get())) {
                                pw = (uint32_t)nm->aval;
                            }
                        }
                    }
                }
            }

            std::string pname = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected port identifier in DPI import");

            while (match(TokenType::TOKEN_LBRACKET)) {
                if (match(TokenType::TOKEN_RBRACKET)) {
                    is_open_array = true;
                } else {
                    auto msb_e = parse_expression();
                    if (match(TokenType::TOKEN_COLON)) {
                        auto lsb_e = parse_expression();
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
                    } else {
                        expect(TokenType::TOKEN_RBRACKET, "Expected ']' in port range");
                    }
                }
            }

            PortNode port(pname, pdir, nullptr, nullptr, psigned, NetKind::WIRE);
            port.type_name = ptype;
            port.width = pw;
            if (ptype == "chandle") {
                port.is_chandle = true;
            }
            port.is_open_array = is_open_array;
            port.is_vectored = has_packed_range;
            port.msb_expr = std::make_unique<NumberNode>(pw > 0 ? pw - 1 : 0, 32);
            port.lsb_expr = std::make_unique<NumberNode>(0, 32);
            dpi_node->tf_ports.push_back(std::move(port));

            if (match(TokenType::TOKEN_COMMA)) continue;
            break;
        }
    }
    expect(TokenType::TOKEN_RPAREN, "Expected ')' closing DPI import port list");
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after DPI import declaration");

    return dpi_node;
}

std::unique_ptr<DpiExportNode> Parser::parse_dpi_export() {
    expect(TokenType::TOKEN_EXPORT, "Expected 'export'");
    if (current.type != TokenType::TOKEN_STRING || (current.text != "DPI-C" && current.text != "DPI")) {
        throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
            ": error: Expected '\"DPI-C\"' or '\"DPI\"' in DPI export (found: '" + current.text + "')");
    }
    advance(); // consume string

    auto node = std::make_unique<DpiExportNode>();

    std::string first_ident = "";
    if (current.type == TokenType::TOKEN_FUNCTION) {
        node->is_task = false;
        advance();
        if (current.type != TokenType::TOKEN_IDENTIFIER) {
            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                ": error: Expected function identifier in DPI export");
        }
        node->sv_name = current.text;
        node->c_name = current.text;
        advance();
    } else if (current.type == TokenType::TOKEN_TASK) {
        node->is_task = true;
        advance();
        if (current.type != TokenType::TOKEN_IDENTIFIER) {
            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                ": error: Expected task identifier in DPI export");
        }
        node->sv_name = current.text;
        node->c_name = current.text;
        advance();
    } else if (current.type == TokenType::TOKEN_IDENTIFIER) {
        first_ident = current.text;
        advance();
        if (match(TokenType::TOKEN_EQUAL) || match(TokenType::TOKEN_ASSIGN)) {
            // consumed '='
        } else {
            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                ": error: Expected '=' after C identifier in DPI export (found: '" + current.text + "')");
        }
        if (current.type == TokenType::TOKEN_FUNCTION) {
            node->is_task = false;
        } else if (current.type == TokenType::TOKEN_TASK) {
            node->is_task = true;
        } else {
            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                ": error: Expected 'function' or 'task' in DPI export");
        }
        advance();
        if (current.type != TokenType::TOKEN_IDENTIFIER) {
            throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
                ": error: Expected function or task identifier in DPI export");
        }
        node->c_name = first_ident;
        node->sv_name = current.text;
        advance();
    } else {
        throw std::runtime_error(current.filename + ":" + std::to_string(current.line) + 
            ": error: Expected 'function', 'task', or C identifier in DPI export");
    }

    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after DPI export declaration");
    return node;
}

std::shared_ptr<PackageNode> Parser::parse_package() {
    expect(TokenType::TOKEN_PACKAGE, "Expected 'package'");
    auto pkg = std::make_shared<PackageNode>();
    pkg->time_unit = !global_timeunit_val.empty() ? global_timeunit_val : Lexer::global_time_unit_str;
    pkg->time_precision = !global_timeprec_val.empty() ? global_timeprec_val : Lexer::global_time_precision_str;
    pkg->defined_in_file = current.filename;
    pkg->defined_on_line = current.line;
    pkg->name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected package name");
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after package name");

    global_packages[pkg->name] = pkg;
    current_parsing_package = pkg;

    while (current.type != TokenType::TOKEN_ENDPACKAGE && current.type != TokenType::TOKEN_EOF) {
        if (current.type == TokenType::TOKEN_SPECIFY) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'specify' block is not permitted inside package per IEEE 1800-2023 section 32");
        }
        if (current.type == TokenType::TOKEN_SYS_SETUP || current.type == TokenType::TOKEN_SYS_HOLD ||
            current.type == TokenType::TOKEN_SYS_WIDTH || current.type == TokenType::TOKEN_SYS_RECOVERY) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: timing check system task '" + current.text + "' is not permitted inside package per IEEE 1800-2023 section 31.8 & 32.7");
        }
        if (current.type == TokenType::TOKEN_FATAL || current.type == TokenType::TOKEN_ERROR ||
            current.type == TokenType::TOKEN_WARNING || current.type == TokenType::TOKEN_INFO) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: severity system task '" + current.text + "' is not permitted in package scope per IEEE 1800-2023 section 20.10");
        }
        if (current.type == TokenType::TOKEN_MODULE || 
            (current.type == TokenType::TOKEN_INTERFACE && peek_token().type != TokenType::TOKEN_CLASS)) {
            std::string loc = current.filename.empty() 
                ? ("line " + std::to_string(current.line)) 
                : (current.filename + ":" + std::to_string(current.line));
            throw std::runtime_error(loc + ": error: [CAS-DTINPCIL] Module or interface declarations and instantiations are illegal in package scope");
        }

        if (current.type == TokenType::TOKEN_PARAMETER || current.type == TokenType::TOKEN_LOCALPARAM) {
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
                        if (current.type == TokenType::TOKEN_STRUCT || current.type == TokenType::TOKEN_UNION) {
                            auto st = parse_struct_or_union_body();
                            struct_typedef_map[pname] = st;
                            if (pkg) {
                                pkg->struct_typedefs[pname] = st;
                                if (st->is_packed && st->total_width > 0) {
                                    VariableDimMetadata svdm;
                                    svdm.name = pname;
                                    svdm.dimensions.push_back(ArrayDimInfo{(int64_t)st->total_width - 1, 0, false});
                                    svdm.is_vector_or_array = true;
                                    pkg->type_dimensions[pname] = svdm;
                                    global_type_dimensions[pname] = svdm;
                                    global_type_dimensions[pkg->name + "::" + pname] = svdm;
                                }
                            }
                            if (match(TokenType::TOKEN_COMMA)) continue;
                            break;
                        }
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
                        pkg->simple_typedefs[pname] = SimpleTypedef(pname, def_type, 32, false);
                        simple_typedef_map[pname] = SimpleTypedef(pname, def_type, 32, false);
                        global_simple_typedefs[pname] = 32;
                    }
                    if (match(TokenType::TOKEN_COMMA)) continue;
                    break;
                }
                expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
                continue;
            }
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
            }
            std::vector<ArrayDimInfo> pdims;
            while (match(TokenType::TOKEN_LBRACKET)) {
                auto l = parse_expression();
                int64_t left_v = 0, right_v = 0;
                if (match(TokenType::TOKEN_COLON)) {
                    auto r = parse_expression();
                    left_v = (int64_t)eval_const_expr_with_params(l.get(), pkg->param_constants);
                    right_v = (int64_t)eval_const_expr_with_params(r.get(), pkg->param_constants);
                }
                expect(TokenType::TOKEN_RBRACKET, "Expected ']' in parameter range");
                pdims.push_back({left_v, right_v, false, false, false});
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

                uint64_t val = eval_const_expr_with_params(val_expr.get(), pkg->param_constants);
                pkg->param_constants[pname] = val;

                if (auto ucat = dynamic_cast<UnpackedConcatNode*>(val_expr.get())) {
                    for (const auto& elem : ucat->elements) {
                        if (auto pm = dynamic_cast<PatternMemberNode*>(elem.get())) {
                            if (!pm->member_name.empty() && pm->value) {
                                try {
                                    uint64_t mv = eval_const_expr_with_params(pm->value.get(), pkg->param_constants);
                                    pkg->param_constants[pname + "." + pm->member_name] = mv;
                                    pkg->param_constants[pm->member_name] = mv;
                                } catch (...) {}
                            }
                        }
                    }
                }

                if (!pdims.empty()) {
                    VariableDimMetadata vdm;
                    vdm.name = pname;
                    vdm.dimensions = pdims;
                    vdm.is_vector_or_array = true;
                    pkg->type_dimensions[pname] = vdm;
                    pkg->type_dimensions[pkg->name + "::" + pname] = vdm;
                }

                ParameterDef pdef;
                pdef.name = pname;
                pdef.type_name = ptype;
                pdef.default_expr = std::move(val_expr);
                pkg->parameters.push_back(std::move(pdef));

                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after parameter declaration");
            continue;
        }

        if (match(TokenType::TOKEN_EVENT)) {
            while (true) {
                std::string ev_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected event identifier in package");
                while (match(TokenType::TOKEN_LBRACKET)) {
                    while (current.type != TokenType::TOKEN_RBRACKET && current.type != TokenType::TOKEN_EOF) advance();
                    expect(TokenType::TOKEN_RBRACKET, "Expected ']' in dimension");
                }
                pkg->events.push_back(ev_name);
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after event declaration");
            continue;
        }

        if (current.type == TokenType::TOKEN_TYPEDEF) {
            auto td = parse_typedef();
            if (td) {
                if (td->enum_type) {
                    pkg->enum_typedefs[td->type_name] = td->enum_type;
                    for (const auto& m : td->enum_type->members) {
                        pkg->enum_constant_map[m.first] = m.second;
                    }
                    VariableDimMetadata edim;
                    edim.name = td->type_name;
                    edim.dimensions.push_back({(int64_t)td->enum_type->base_width - 1, 0, false, false, false});
                    edim.is_vector_or_array = true;
                    edim.unpacked_dims = 0;
                    pkg->type_dimensions[td->type_name] = edim;
                    global_type_dimensions[td->type_name] = edim;
                    global_type_dimensions[pkg->name + "::" + td->type_name] = edim;
                }
                if (td->struct_type) {
                    pkg->struct_typedefs[td->type_name] = td->struct_type;
                    VariableDimMetadata sdim;
                    sdim.name = td->type_name;
                    sdim.dimensions.push_back({(int64_t)td->struct_type->total_width - 1, 0, false, false, false});
                    sdim.is_vector_or_array = true;
                    sdim.unpacked_dims = 0;
                    pkg->type_dimensions[td->type_name] = sdim;
                    global_type_dimensions[td->type_name] = sdim;
                    global_type_dimensions[pkg->name + "::" + td->type_name] = sdim;
                }
                if (!td->base_type.empty()) {
                    pkg->simple_typedefs[td->type_name] = {td->type_name, td->base_type, td->width, td->is_signed};
                }
                pkg->typedefs.push_back(std::move(td));
            }
            continue;
        }

        bool has_pkg_virt_qual = false;
        bool has_pkg_stat_qual = false;
        bool has_pkg_ext_qual = false;
        if (current.type == TokenType::TOKEN_VIRTUAL && peek_token().type != TokenType::TOKEN_CLASS && peek_token().type != TokenType::TOKEN_INTERFACE) {
            has_pkg_virt_qual = true;
            advance();
        }
        if (current.type == TokenType::TOKEN_STATIC) {
            has_pkg_stat_qual = true;
            advance();
        }
        if (current.type == TokenType::TOKEN_EXTERN) {
            has_pkg_ext_qual = true;
            advance();
        }

        if (match(TokenType::TOKEN_FUNCTION)) {
            auto fn = parse_function();
            if (fn) {
                if (fn->name.find("::") != std::string::npos) {
                    if (has_pkg_virt_qual || has_pkg_stat_qual || has_pkg_ext_qual || fn->is_static) {
                        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body method implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + fn->name + "'");
                    }
                    bind_out_of_body_function(std::move(fn));
                } else {
                    fn->scope = pkg->name;
                    pkg->function_map[fn->name] = fn.get();
                    pkg->functions.push_back(std::move(fn));
                }
            }
            continue;
        }

        if (match(TokenType::TOKEN_TASK)) {
            auto t = parse_task();
            if (t) {
                if (t->name.find("::") != std::string::npos) {
                    if (has_pkg_virt_qual || has_pkg_stat_qual || has_pkg_ext_qual || t->is_static) {
                        throw std::runtime_error("[CAS-DTINPCIL] Out-of-body task implementation cannot specify qualifiers ('virtual', 'static', 'extern') per IEEE 1800-2023 section 8.24: '" + t->name + "'");
                    }
                    bind_out_of_body_task(std::move(t));
                } else {
                    t->scope = pkg->name;
                    pkg->task_map[t->name] = t.get();
                    pkg->tasks.push_back(std::move(t));
                }
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_VIRTUAL && peek_token().type == TokenType::TOKEN_CLASS) {
            advance(); // consume 'virtual'
            auto cls = parse_class(false, true);
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                pkg->class_map[scls->name] = scls.get();
                pkg->classes.push_back(scls);
                class_map[scls->name] = scls;
                class_map[pkg->name + "::" + scls->name] = scls;
                global_classes.push_back(scls);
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

        if (current.type == TokenType::TOKEN_INTERFACE && peek_token().type == TokenType::TOKEN_CLASS) {
            advance(); // consume 'interface'
            auto cls = parse_class(true);
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                pkg->class_map[scls->name] = scls.get();
                pkg->classes.push_back(scls);
                class_map[scls->name] = scls;
                class_map[pkg->name + "::" + scls->name] = scls;
                global_classes.push_back(scls);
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

        if (current.type == TokenType::TOKEN_CLASS) {
            auto cls = parse_class();
            if (cls) {
                std::shared_ptr<ClassNode> scls = std::move(cls);
                pkg->class_map[scls->name] = scls.get();
                pkg->classes.push_back(scls);
                class_map[scls->name] = scls;
                class_map[pkg->name + "::" + scls->name] = scls;
                global_classes.push_back(scls);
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

        if (current.type == TokenType::TOKEN_LET) {
            auto let_decl = parse_let_declaration();
            if (let_decl) {
                pkg->let_decls.push_back(let_decl);
                pkg->let_decl_map[let_decl->name] = let_decl;
                global_let_decls[pkg->name + "::" + let_decl->name] = let_decl;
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
                std::string cname = cg->name;
                std::shared_ptr<CovergroupNode> scg = std::move(cg);
                covergroup_map[cname] = scg;
                covergroup_map[pkg->name + "::" + cname] = scg;
                global_covergroups.push_back(scg);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_IMPORT) {
            if (peek_token().type == TokenType::TOKEN_STRING) {
                auto dpi = parse_dpi_import();
                if (dpi) {
                    std::shared_ptr<DpiImportNode> sdpi = std::move(dpi);
                    pkg->dpi_import_map[sdpi->sv_name] = sdpi.get();
                    pkg->dpi_imports.push_back(sdpi);
                }
            } else {
                advance(); // consume 'import'
                while (true) {
                    std::string imp_pkg_name = current.text;
                    expect(TokenType::TOKEN_IDENTIFIER, "Expected package name in import");
                    expect(TokenType::TOKEN_COLON_COLON, "Expected '::' after package name in import");
                    if (match(TokenType::TOKEN_STAR)) {
                        pkg->wildcard_imports.push_back(imp_pkg_name);
                    } else {
                        std::string item_name = current.text;
                        expect(TokenType::TOKEN_IDENTIFIER, "Expected item name or '*' in import");
                        pkg->explicit_imports[item_name] = {imp_pkg_name, item_name};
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
                pkg->dpi_export_map[sexp->c_name] = sexp.get();
                pkg->dpi_export_map[sexp->sv_name] = sexp.get();
                pkg->dpi_exports.push_back(sexp);
            }
            continue;
        }

        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            Token next = peek_token();
            if (next.type == TokenType::TOKEN_HASH) {
                std::string loc = current.filename.empty() 
                    ? ("line " + std::to_string(current.line)) 
                    : (current.filename + ":" + std::to_string(current.line));
                throw std::runtime_error(loc + ": error: [CAS-DTINPCIL] Module or interface declarations and instantiations are illegal in package scope");
            }
            if (next.type == TokenType::TOKEN_IDENTIFIER) {
                Token after_next = peek_token_n(2);
                if (after_next.type == TokenType::TOKEN_LPAREN) {
                    std::string loc = current.filename.empty() 
                        ? ("line " + std::to_string(current.line)) 
                        : (current.filename + ":" + std::to_string(current.line));
                    throw std::runtime_error(loc + ": error: [CAS-DTINPCIL] Module or interface declarations and instantiations are illegal in package scope");
                }
            }
        }

        if (current.type == TokenType::TOKEN_LOGIC || current.type == TokenType::TOKEN_WIRE || 
            current.type == TokenType::TOKEN_WAND  || current.type == TokenType::TOKEN_WOR  || 
            current.type == TokenType::TOKEN_TRI   || current.type == TokenType::TOKEN_REG  || 
            current.type == TokenType::TOKEN_INTEGER || current.type == TokenType::TOKEN_BIT ||
            current.type == TokenType::TOKEN_SIGNED || current.type == TokenType::TOKEN_UNSIGNED ||
            (current.type == TokenType::TOKEN_IDENTIFIER && (current.text == "int" || current.text == "byte" || current.text == "shortint" || current.text == "longint" || current.text == "real" || is_type_identifier(current.text) || is_class(current.text)))) {
            
            NetKind pkind = NetKind::VAR;
            if (current.type == TokenType::TOKEN_WIRE) pkind = NetKind::WIRE;
            else if (current.type == TokenType::TOKEN_WAND) pkind = NetKind::WAND;
            else if (current.type == TokenType::TOKEN_WOR) pkind = NetKind::WOR;
            else if (current.type == TokenType::TOKEN_TRI) pkind = NetKind::TRI;
            std::string tname = current.text;
            bool is_class_sig = is_class(tname);
            if (is_class_sig) pkind = NetKind::VAR;
            bool is_signed_sig = (current.type == TokenType::TOKEN_SIGNED);
            advance();

            if (match(TokenType::TOKEN_SIGNED)) {
                is_signed_sig = true;
            } else if (match(TokenType::TOKEN_UNSIGNED)) {
                is_signed_sig = false;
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

            while (true) {
                std::string sname = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected signal identifier in package");
                PortNode pnode(sname, "internal", msb ? msb->clone() : nullptr, lsb ? lsb->clone() : nullptr, is_signed_sig, pkind);
                pnode.type_name = tname;
                if (is_class_sig) {
                    pnode.is_class_handle = true;
                    pnode.class_type_name = tname;
                }
                pnode.packed_dimensions = packed_dims;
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
                }

                pkg->signal_map[sname] = pkg->signals.size();
                pkg->signals.push_back(std::move(pnode));
                if (match(TokenType::TOKEN_COMMA)) continue;
                break;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after package signal declaration");
            continue;
        }

        advance();
    }

    expect(TokenType::TOKEN_ENDPACKAGE, "Expected 'endpackage'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            if (!pkg->name.empty() && current.text != pkg->name) {
                throw std::runtime_error("End label '" + current.text + "' does not match package name '" + pkg->name + "'");
            }
            advance();
        }
    }
    current_parsing_package = nullptr;
    return pkg;
}

std::shared_ptr<ConfigNode> Parser::parse_config() {
    expect(TokenType::TOKEN_CONFIG, "Expected 'config'");
    auto cfg = std::make_shared<ConfigNode>();
    cfg->defined_in_file = current.filename;
    cfg->defined_on_line = current.line;
    cfg->name = current.text;
    expect(TokenType::TOKEN_IDENTIFIER, "Expected config identifier");
    expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after config identifier");

    global_configs[cfg->name] = cfg;

    while (current.type != TokenType::TOKEN_ENDCONFIG && current.type != TokenType::TOKEN_EOF) {
        if (current.type == TokenType::TOKEN_INITIAL ||
            current.type == TokenType::TOKEN_ALWAYS ||
            current.type == TokenType::TOKEN_ALWAYS_COMB ||
            current.type == TokenType::TOKEN_ALWAYS_FF ||
            current.type == TokenType::TOKEN_ALWAYS_LATCH ||
            current.type == TokenType::TOKEN_ASSIGN ||
            current.type == TokenType::TOKEN_IF ||
            current.type == TokenType::TOKEN_FOR ||
            current.type == TokenType::TOKEN_WHILE ||
            current.type == TokenType::TOKEN_REPEAT ||
            current.type == TokenType::TOKEN_FOREVER) {
            std::string loc = current.filename.empty() 
                ? ("line " + std::to_string(current.line)) 
                : (current.filename + ":" + std::to_string(current.line));
            throw std::runtime_error(loc + ": error: [CAS-DTINPCIL] Procedural blocks, statements, and continuous assignments are illegal in config scope");
        }

        if (match(TokenType::TOKEN_DESIGN)) {
            std::string first_id = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected design top module identifier");
            if (match(TokenType::TOKEN_DOT)) {
                cfg->design_lib = first_id;
                cfg->design_top_module = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected top module identifier after '.' in design clause");
            } else {
                cfg->design_top_module = first_id;
            }
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                advance();
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after design statement");
            continue;
        }

        if (match(TokenType::TOKEN_DEFAULT)) {
            expect(TokenType::TOKEN_LIBLIST, "Expected 'liblist' after 'default'");
            while (current.type != TokenType::TOKEN_SEMICOLON && current.type != TokenType::TOKEN_EOF) {
                if (current.type == TokenType::TOKEN_IDENTIFIER) {
                    cfg->default_liblist.push_back(current.text);
                }
                advance();
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after default liblist");
            continue;
        }

        if (match(TokenType::TOKEN_INSTANCE)) {
            auto rule = std::make_unique<ConfigRuleNode>();
            rule->rule_type = ConfigRuleType::INSTANCE;

            std::string hier_path = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected instance path");
            while (match(TokenType::TOKEN_DOT)) {
                hier_path += "." + current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected identifier after '.' in instance path");
            }
            rule->target_path = hier_path;

            expect(TokenType::TOKEN_USE, "Expected 'use' after instance path");

            std::string first_id = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected cell identifier after 'use'");
            if (match(TokenType::TOKEN_DOT)) {
                rule->lib_name = first_id;
                rule->cell_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected cell name after '.'");
            } else {
                rule->cell_name = first_id;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after instance rule");

            cfg->instance_cell_map[rule->target_path] = rule->cell_name;
            cfg->rules.push_back(std::move(rule));
            continue;
        }

        if (match(TokenType::TOKEN_CELL)) {
            auto rule = std::make_unique<ConfigRuleNode>();
            rule->rule_type = ConfigRuleType::CELL;

            std::string cell_target = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected cell identifier");
            rule->target_path = cell_target;

            expect(TokenType::TOKEN_USE, "Expected 'use' after cell identifier");

            std::string first_id = current.text;
            expect(TokenType::TOKEN_IDENTIFIER, "Expected cell identifier after 'use'");
            if (match(TokenType::TOKEN_DOT)) {
                rule->lib_name = first_id;
                rule->cell_name = current.text;
                expect(TokenType::TOKEN_IDENTIFIER, "Expected cell name after '.'");
            } else {
                rule->cell_name = first_id;
            }
            expect(TokenType::TOKEN_SEMICOLON, "Expected ';' after cell rule");

            cfg->cell_rebind_map[rule->target_path] = rule->cell_name;
            cfg->rules.push_back(std::move(rule));
            continue;
        }

        if (match(TokenType::TOKEN_SEMICOLON)) {
            continue;
        }

        std::string loc = current.filename.empty() 
            ? ("line " + std::to_string(current.line)) 
            : (current.filename + ":" + std::to_string(current.line));
        throw std::runtime_error(loc + ": error: Unexpected token in config declaration: '" + current.text + "'");
    }

    expect(TokenType::TOKEN_ENDCONFIG, "Expected 'endconfig'");
    if (match(TokenType::TOKEN_COLON)) {
        if (current.type == TokenType::TOKEN_IDENTIFIER) {
            advance();
        }
    }
    return cfg;
}

