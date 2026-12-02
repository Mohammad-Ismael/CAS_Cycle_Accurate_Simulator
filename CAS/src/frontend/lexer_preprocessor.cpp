#include "../../include/frontend/lexer.hpp"
#include "../../include/frontend/number_parser.hpp"
#include <cctype>
#include <stdexcept>
#include <fstream>
#include <sstream>
#include <cmath>
#include <functional>

void Lexer::handle_include() {
    skip_whitespace_and_comments();
    char q = advance();
    if (q != '"' && q != '<') {
        throw std::runtime_error(get_current_location() + ": Expected '\"' after `include");
    }
    char close_q = (q == '"') ? '"' : '>';
    std::string inc_path = "";
    while (peek() != close_q && peek() != '\0' && peek() != '\n') {
        inc_path += advance();
    }
    if (peek() == close_q) advance();

    std::string parent_file = file_stack.back().filename;
    size_t parent_line = file_stack.back().line;

    std::string full_path = current_dir.empty() ? inc_path : (current_dir + "/" + inc_path);
    std::ifstream f(full_path);
    if (!f.is_open()) {
        f.open(inc_path);
        if (!f.is_open()) {
            for (const auto& inc_dir : global_include_dirs) {
                std::string p = inc_dir.empty() ? inc_path : (inc_dir + "/" + inc_path);
                f.open(p);
                if (f.is_open()) {
                    full_path = p;
                    break;
                }
            }
        }
    }
    if (!f.is_open()) {
        static const std::vector<std::string> std_dirs = {
            "/app/CAS/include/std_sv",
            "CAS/include/std_sv",
            "../include/std_sv",
            "include/std_sv"
        };
        for (const auto& sdir : std_dirs) {
            std::string p = sdir + "/" + inc_path;
            f.open(p);
            if (f.is_open()) {
                full_path = p;
                break;
            }
        }
    }
    if (!f.is_open() && inc_path == "uvm_macros.svh") {
        static const std::string builtin_uvm_macros =
            "`ifndef UVM_MACROS_SVH\n"
            "`define UVM_MACROS_SVH\n"
            "`define uvm_info(ID, MSG, VERBOSITY) $display(\"[%s] %s\", ID, MSG)\n"
            "`define uvm_warning(ID, MSG) $display(\"[UVM_WARNING %s] %s\", ID, MSG)\n"
            "`define uvm_error(ID, MSG) $display(\"[UVM_ERROR %s] %s\", ID, MSG)\n"
            "`define uvm_fatal(ID, MSG) begin $display(\"[UVM_FATAL %s] %s\", ID, MSG); $finish; end\n"
            "`define uvm_component_utils(T)\n"
            "`define uvm_object_utils(T)\n"
            "`endif\n";
        include_depth++;
        file_stack.push_back({inc_path, builtin_uvm_macros, 0, 1});
        return;
    }
    if (!f.is_open()) {
        throw std::runtime_error(get_current_location() + ": Cannot open `include file: " + inc_path);
    }

    std::stringstream ss;
    ss << f.rdbuf();
    std::string content = ss.str();

    include_depth++;
    if (debug_out) {
        std::string indent(include_depth * 2, ' ');
        *debug_out << "  " << indent << "└── [Preprocessor `include] '" << inc_path 
                   << "' (included by " << parent_file << ":" << parent_line 
                   << ", " << content.size() << " bytes)\n";
    }

    file_stack.push_back({full_path, content, 0, 1});
}

double Lexer::parse_time_fs_real(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (std::isdigit(s[i]) || s[i] == '.')) i++;
    double num = 1.0;
    if (i > 0) {
        try { num = std::stod(s.substr(0, i)); } catch (...) { num = 1.0; }
    }
    std::string unit = s.substr(i);
    while (!unit.empty() && std::isspace(unit.front())) unit.erase(unit.begin());
    while (!unit.empty() && std::isspace(unit.back())) unit.pop_back();
    double mult = 1e15; // default 1s
    if (unit == "s") mult = 1e15;
    else if (unit == "ms") mult = 1e12;
    else if (unit == "us") mult = 1e9;
    else if (unit == "ns") mult = 1e6;
    else if (unit == "ps") mult = 1e3;
    else if (unit == "fs") mult = 1.0;
    return num * mult;
}

uint64_t Lexer::parse_time_fs(const std::string& s) {
    return static_cast<uint64_t>(std::round(parse_time_fs_real(s)));
}

void Lexer::handle_timescale() {
    auto& cur = file_stack.back();
    while (cur.cursor < cur.src.size() && (cur.src[cur.cursor] == ' ' || cur.src[cur.cursor] == '\t')) {
        cur.cursor++;
    }
    std::string unit_str = "";
    while (cur.cursor < cur.src.size() && cur.src[cur.cursor] != '/' && cur.src[cur.cursor] != '\n' && cur.src[cur.cursor] != '\0') {
        if (!std::isspace(cur.src[cur.cursor])) unit_str += cur.src[cur.cursor];
        cur.cursor++;
    }
    if (cur.cursor < cur.src.size() && cur.src[cur.cursor] == '/') {
        cur.cursor++;
    }
    while (cur.cursor < cur.src.size() && (cur.src[cur.cursor] == ' ' || cur.src[cur.cursor] == '\t')) {
        cur.cursor++;
    }
    std::string prec_str = "";
    while (cur.cursor < cur.src.size() && cur.src[cur.cursor] != '\n' && cur.src[cur.cursor] != '\0') {
        if (!std::isspace(cur.src[cur.cursor])) prec_str += cur.src[cur.cursor];
        cur.cursor++;
    }
    if (unit_str.empty() || prec_str.empty()) {
        throw std::runtime_error("Invalid `timescale directive: requires unit and precision per IEEE 1800-2023 22.7");
    }

    auto expand_macro_str = [](std::string& s) {
        if (!s.empty() && s[0] == '`') {
            std::string key = s.substr(1);
            if (global_defines.count(key)) {
                s = global_defines[key];
            }
        }
        std::string cleaned;
        for (char c : s) {
            if (c != '"' && c != '\'' && !std::isspace((unsigned char)c)) cleaned.push_back(c);
        }
        s = cleaned;
    };
    expand_macro_str(unit_str);
    expand_macro_str(prec_str);

    auto validate_time_spec = [](const std::string& str) {
        size_t idx = 0;
        while (idx < str.size() && std::isdigit((unsigned char)str[idx])) idx++;
        if (idx == 0) throw std::runtime_error("Invalid `timescale integer part: '" + str + "'");
        int num = std::stoi(str.substr(0, idx));
        if (num != 1 && num != 10 && num != 100) {
            throw std::runtime_error("`timescale integer part must be 1, 10, or 100 per IEEE 1800-2023 22.7 (got " + std::to_string(num) + ")");
        }
        std::string unit = str.substr(idx);
        if (unit != "s" && unit != "ms" && unit != "us" && unit != "ns" && unit != "ps" && unit != "fs") {
            throw std::runtime_error("Invalid `timescale unit: '" + unit + "' per IEEE 1800-2023 22.7");
        }
    };
    validate_time_spec(unit_str);
    validate_time_spec(prec_str);

    global_timescale_encountered = true;
    global_time_unit_str = unit_str;
    global_time_precision_str = prec_str;
    size_t u_idx = 0;
    while (u_idx < prec_str.size() && (std::isdigit((unsigned char)prec_str[u_idx]) || std::isspace((unsigned char)prec_str[u_idx]))) {
        u_idx++;
    }
    global_time_precision_unit = (u_idx < prec_str.size()) ? prec_str.substr(u_idx) : "ps";

    uint64_t unit_fs = parse_time_fs(unit_str);
    uint64_t prec_fs = parse_time_fs(prec_str);
    if (prec_fs > unit_fs) {
        throw std::runtime_error("`timescale precision cannot be larger than time unit per IEEE 1800-2023 22.7");
    }
    if (prec_fs > 0 && unit_fs >= prec_fs) {
        global_timescale_ratio = unit_fs / prec_fs;
    } else {
        global_timescale_ratio = 1;
    }
}

std::string Lexer::parse_macro_ident() {
    std::string s = "";
    if (peek() == '\\') {
        advance();
        std::string raw = "";
        while (peek() != '\0' && !std::isspace(static_cast<unsigned char>(peek()))) {
            raw += advance();
        }
        if (peek() == ' ' || peek() == '\t') {
            advance();
        }
        bool pure = !raw.empty();
        for (char ch : raw) {
            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') {
                pure = false;
                break;
            }
        }
        return pure ? raw : ("\\" + raw);
    }
    while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_') s += advance();
    return s;
}

void Lexer::skip_inactive_block() {
    int depth = 0;
    while (!file_stack.empty()) {
        char c = advance();
        if (c == '\0') break;
        if (c == '/' && peek() == '/') {
            while (peek() != '\n' && peek() != '\0') advance();
            continue;
        }
        if (c == '/' && peek() == '*') {
            advance();
            while (true) {
                if (peek() == '\0') break;
                if (peek() == '*' && peek_next() == '/') {
                    advance(); advance(); break;
                }
                advance();
            }
            continue;
        }
        if (c == '`') {
            std::string dir = "";
            while (std::isalnum(peek()) || peek() == '_') dir += advance();
            if (dir == "ifdef" || dir == "ifndef") {
                depth++;
            } else if (dir == "endif") {
                if (depth > 0) {
                    depth--;
                } else {
                    if (!cond_stack.empty()) cond_stack.pop_back();
                    return;
                }
            } else if (dir == "else") {
                if (depth == 0) {
                    bool parent_active = cond_stack.size() > 1 ? cond_stack[cond_stack.size() - 2].is_active : true;
                    if (parent_active && !cond_stack.back().branch_taken) {
                        cond_stack.back().is_active = true;
                        cond_stack.back().branch_taken = true;
                        return;
                    }
                }
            } else if (dir == "elsif") {
                if (depth == 0) {
                    bool parent_active = cond_stack.size() > 1 ? cond_stack[cond_stack.size() - 2].is_active : true;
                    bool cond = evaluate_pp_condition();
                    if (parent_active && !cond_stack.back().branch_taken && cond) {
                        cond_stack.back().is_active = true;
                        cond_stack.back().branch_taken = true;
                        return;
                    }
                }
            }
        }
    }
}

bool Lexer::evaluate_pp_condition() {
    while (std::isspace(peek()) && peek() != '\n') advance();
    if (peek() != '(') {
        std::string mname = parse_macro_ident();
        return global_defines.find(mname) != global_defines.end();
    }
    advance(); // consume '('

    auto skip_ws = [this]() {
        while (std::isspace(peek()) && peek() != '\n') advance();
    };

    std::function<bool()> parse_or;
    std::function<bool()> parse_and;
    std::function<bool()> parse_unary;
    std::function<bool()> parse_prim;

    parse_prim = [&]() -> bool {
        skip_ws();
        if (peek() == '(') {
            advance();
            bool v = parse_or();
            skip_ws();
            if (peek() == ')') advance();
            return v;
        }
        std::string id = "";
        while (std::isalnum(peek()) || peek() == '_') id += advance();
        skip_ws();
        if (id == "1") return true;
        if (id == "0") return false;
        return global_defines.find(id) != global_defines.end();
    };

    parse_unary = [&]() -> bool {
        skip_ws();
        if (peek() == '!') {
            advance();
            return !parse_unary();
        }
        return parse_prim();
    };

    parse_and = [&]() -> bool {
        bool left = parse_unary();
        skip_ws();
        while (peek() == '&') {
            advance();
            if (peek() == '&') advance();
            bool right = parse_unary();
            left = left && right;
            skip_ws();
        }
        return left;
    };

    parse_or = [&]() -> bool {
        bool left = parse_and();
        skip_ws();
        while (peek() == '|') {
            advance();
            if (peek() == '|') advance();
            bool right = parse_and();
            left = left || right;
            skip_ws();
        }
        return left;
    };

    bool res = parse_or();
    skip_ws();
    if (peek() == ')') advance();
    return res;
}

void Lexer::skip_whitespace_and_comments() {
    while (!file_stack.empty()) {
        auto& cur = file_stack.back();
        if (cur.cursor >= cur.src.size()) {
            if (debug_out && file_stack.size() > 1) {
                std::string indent(include_depth * 2, ' ');
                *debug_out << "  " << indent << "└── [EOF Reached] Returning to '" 
                           << file_stack[file_stack.size() - 2].filename << "'\n";
            }
            if (include_depth > 0) include_depth--;
            file_stack.pop_back();
            continue;
        }

        char c = peek();
        if (std::isspace(c)) {
            advance();
        } else if (c == '\\') {
            size_t look = cur.cursor + 1;
            while (look < cur.src.size() && (cur.src[look] == ' ' || cur.src[look] == '\t')) look++;
            if (look < cur.src.size() && cur.src[look] == '\r') look++;
            if (look < cur.src.size() && cur.src[look] == '\n') {
                cur.cursor = look + 1;
                cur.line++;
                continue;
            } else {
                break;
            }
        } else if (c == '/' && cur.cursor + 1 < cur.src.size() && cur.src[cur.cursor + 1] == '/') {
            while (peek() != '\n' && peek() != '\0') advance();
        } else if (c == '/' && cur.cursor + 1 < cur.src.size() && cur.src[cur.cursor + 1] == '*') {
            advance(); advance();
            while (!(peek() == '*' && cur.cursor + 1 < cur.src.size() && cur.src[cur.cursor + 1] == '/')) {
                if (peek() == '\0') break;
                advance();
            }
            if (peek() != '\0') { advance(); advance(); }
        } else if (c == '(' && cur.cursor + 1 < cur.src.size() && cur.src[cur.cursor + 1] == '*') {
            // Check if this is an attribute (* ... *) or a sensitivity list (*)
            size_t look = cur.cursor + 2;
            while (look < cur.src.size() && std::isspace(static_cast<unsigned char>(cur.src[look]))) look++;
            if (look < cur.src.size() && cur.src[look] == ')') {
                // This is (*), not an attribute instance
                break;
            }
            // Skip attribute instance (* ... *)
            advance(); advance();
            while (!(peek() == '*' && cur.cursor + 1 < cur.src.size() && cur.src[cur.cursor + 1] == ')')) {
                if (peek() == '\0') break;
                advance();
            }
            if (peek() != '\0') { advance(); advance(); }
        } else if (c == '`') {
            advance();
            std::string directive = parse_macro_ident();

            bool is_active = cond_stack.empty() ? true : cond_stack.back().is_active;

            if (directive == "include") {
                if (is_active) handle_include();
                else while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "timescale") {
                if (is_active) handle_timescale();
                else while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "define") {
                if (is_active) {
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    std::string mname = parse_macro_ident();
                    if (mname == "define" || mname == "undef" || mname == "ifdef" || mname == "ifndef" ||
                        mname == "else" || mname == "elsif" || mname == "endif" || mname == "include" ||
                        mname == "timescale" || mname == "resetall" || mname == "line" || mname == "pragma") {
                        throw std::runtime_error("Compiler directive name cannot be redefined as a macro per IEEE 1800-2023 22.5.1");
                    }
                    std::vector<std::string> formals;
                    std::vector<std::string> defaults;
                    bool has_args = false;
                    if (peek() == '(') {
                        has_args = true;
                        advance();
                        while (peek() != ')' && peek() != '\0') {
                            while (std::isspace(peek()) && peek() != '\n') advance();
                            std::string arg = "";
                            while (std::isalnum(peek()) || peek() == '_') arg += advance();
                            while (std::isspace(peek()) && peek() != '\n') advance();
                            std::string def_val = "";
                            if (peek() == '=') {
                                advance();
                                while (std::isspace(peek()) && peek() != '\n') advance();
                                int paren_d = 0;
                                while (peek() != '\0') {
                                    if (peek() == '(') { paren_d++; def_val += advance(); }
                                    else if (peek() == ')') {
                                        if (paren_d > 0) { paren_d--; def_val += advance(); }
                                        else break;
                                    } else if (peek() == ',' && paren_d == 0) {
                                        break;
                                    } else {
                                        def_val += advance();
                                    }
                                }
                                while (!def_val.empty() && std::isspace(def_val.back())) def_val.pop_back();
                            }
                            if (!arg.empty()) {
                                formals.push_back(arg);
                                defaults.push_back(def_val);
                            }
                            while (std::isspace(peek()) && peek() != '\n') advance();
                            if (peek() == ',') advance();
                        }
                        if (peek() == ')') advance();
                    }
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    std::string mval = "";
                    bool in_line_comment = false;
                    bool in_block_comment = false;
                    while (peek() != '\0') {
                        if (peek() == '\\') {
                            size_t look = cur.cursor + 1;
                            while (look < cur.src.size() && (cur.src[look] == ' ' || cur.src[look] == '\t')) look++;
                            if (look < cur.src.size() && cur.src[look] == '\r') look++;
                            if (look < cur.src.size() && cur.src[look] == '\n') {
                                cur.cursor = look + 1;
                                cur.line++;
                                in_line_comment = false;
                                mval += ' ';
                                continue;
                            }
                        }
                        if (peek() == '\n') break;
                        if (!in_line_comment && !in_block_comment) {
                            if (peek() == '/' && peek_next() == '/') {
                                in_line_comment = true;
                                advance(); advance();
                                continue;
                            }
                            if (peek() == '/' && peek_next() == '*') {
                                in_block_comment = true;
                                advance(); advance();
                                continue;
                            }
                        }
                        if (in_line_comment) {
                            advance();
                            continue;
                        }
                        if (in_block_comment) {
                            if (peek() == '*' && peek_next() == '/') {
                                advance(); advance();
                                in_block_comment = false;
                                continue;
                            }
                            advance();
                            continue;
                        }
                        mval += advance();
                    }
                    while (!mval.empty() && (mval.back() == '\r' || mval.back() == ' ' || mval.back() == '\t')) {
                        mval.pop_back();
                    }
                    global_defines[mname] = mval;
                    global_macro_defs[mname] = {mname, formals, defaults, has_args, mval};
                } else {
                    while (peek() != '\0') {
                        if (peek() == '\\') {
                            size_t look = cur.cursor + 1;
                            while (look < cur.src.size() && (cur.src[look] == ' ' || cur.src[look] == '\t')) look++;
                            if (look < cur.src.size() && cur.src[look] == '\r') look++;
                            if (look < cur.src.size() && cur.src[look] == '\n') {
                                cur.cursor = look + 1;
                                cur.line++;
                                continue;
                            }
                        }
                        if (peek() == '\n') break;
                        advance();
                    }
                }
            } else if (directive == "undef") {
                if (is_active) {
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    std::string mname = parse_macro_ident();
                    global_defines.erase(mname);
                    global_macro_defs.erase(mname);
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "ifdef") {
                bool cond = is_active && evaluate_pp_condition();
                cond_stack.push_back({cond, cond});
                if (!cond) skip_inactive_block();
            } else if (directive == "ifndef") {
                bool cond = is_active && !evaluate_pp_condition();
                cond_stack.push_back({cond, cond});
                if (!cond) skip_inactive_block();
            } else if (directive == "else") {
                if (!cond_stack.empty()) {
                    bool parent = cond_stack.size() > 1 ? cond_stack[cond_stack.size() - 2].is_active : true;
                    bool cond = parent && !cond_stack.back().branch_taken;
                    cond_stack.back().is_active = cond;
                    cond_stack.back().branch_taken = true;
                    if (!cond) skip_inactive_block();
                }
            } else if (directive == "elsif") {
                if (!cond_stack.empty()) {
                    bool parent = cond_stack.size() > 1 ? cond_stack[cond_stack.size() - 2].is_active : true;
                    bool cond = parent && !cond_stack.back().branch_taken && evaluate_pp_condition();
                    cond_stack.back().is_active = cond;
                    if (cond) cond_stack.back().branch_taken = true;
                    if (!cond) skip_inactive_block();
                }
            } else if (directive == "error") {
                if (is_active) {
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    std::string msg = "";
                    while (peek() != '\n' && peek() != '\0') msg += advance();
                    throw std::runtime_error("[PREPROC-ERROR] `error directive: " + msg);
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "fatal") {
                if (is_active) {
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    std::string msg = "";
                    while (peek() != '\n' && peek() != '\0') msg += advance();
                    throw std::runtime_error("[PREPROC-FATAL] `fatal directive: " + msg);
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "warning" || directive == "info") {
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "endif") {
                if (!cond_stack.empty()) cond_stack.pop_back();
            } else if (directive == "line") {
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string num_str = "";
                while (std::isdigit(peek())) num_str += advance();
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string fname = "";
                bool has_quotes = false;
                if (peek() == '"') {
                    has_quotes = true;
                    advance();
                    while (peek() != '"' && peek() != '\n' && peek() != '\0') fname += advance();
                    if (peek() == '"') advance();
                }
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string level_str = "";
                while (std::isdigit(peek())) level_str += advance();
                while (peek() != '\n' && peek() != '\0') advance();
                if (num_str.empty() || std::stoi(num_str) <= 0 || !has_quotes || fname.empty() || level_str.empty() || (level_str != "0" && level_str != "1" && level_str != "2")) {
                    throw std::runtime_error("Invalid `line directive per IEEE 1800-2023 22.12");
                }
                cur.line = std::stoi(num_str) - 1;
                cur.filename = fname;
            } else if (directive == "pragma") {
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string pname = "";
                while (std::isalnum(peek()) || peek() == '_') pname += advance();
                if (pname.empty()) {
                    throw std::runtime_error("`pragma directive requires pragma name per IEEE 1800-2023 22.11");
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "unconnected_drive") {
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string uarg = "";
                while (std::isalnum(peek()) || peek() == '_') uarg += advance();
                if (uarg != "pull0" && uarg != "pull1") {
                    throw std::runtime_error("`unconnected_drive requires pull0 or pull1 per IEEE 1800-2023 22.9");
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "nounconnected_drive") {
                while (std::isspace(peek()) && peek() != '\n') advance();
                if (peek() != '\n' && peek() != '\0' && peek() != '/') {
                    throw std::runtime_error("`nounconnected_drive takes no arguments per IEEE 1800-2023 22.9");
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "resetall") {
                if (design_element_depth > 0) {
                    throw std::runtime_error("`resetall is not permitted inside a design element per IEEE 1800-2023 22.3");
                }
                while (peek() != '\n' && peek() != '\0') advance();
            } else if (directive == "default_nettype") {
                while (std::isspace(peek()) && peek() != '\n') advance();
                std::string nt = "";
                while (std::isalnum(peek()) || peek() == '_') nt += advance();
                while (peek() != '\n' && peek() != '\0') advance();
                if (!nt.empty()) global_default_nettype = nt;
            } else if (directive == "celldefine" || 
                       directive == "endcelldefine" || directive == "begin_keywords" || directive == "end_keywords" ||
                       directive == "suppress_faults" || directive == "nosuppress_faults" ||
                       directive == "enable_portfaults" || directive == "disable_portfaults" ||
                       directive.rfind("delay_mode_", 0) == 0 || directive == "default_decay_time" ||
                       directive == "default_trireg_strength" || directive == "autoexpand_vectornets" ||
                       directive == "accelerate" || directive == "noaccelerate" ||
                       directive == "expand_vectornets" || directive == "noexpand_vectornets" ||
                       directive == "verilog" || directive == "protect" || directive == "endprotect" ||
                       directive == "uselib" || directive == "verilator_config") {
                if (directive == "verilator_config") {
                    // Skip everything until EOF in verilator_config mode
                    while (advance() != '\0') {}
                } else {
                    while (peek() != '\n' && peek() != '\0') advance();
                }
            } else if (directive == "__FILE__") {
                if (is_active) {
                    std::string f = cur.filename;
                    for (auto it = file_stack.rbegin(); it != file_stack.rend(); ++it) {
                        if (!it->filename.empty() && it->filename.front() != '<') {
                            f = it->filename;
                            break;
                        }
                    }
                    file_stack.push_back({"<__FILE__>", "\"" + f + "\"", 0, cur.line});
                }
            } else if (directive == "__LINE__") {
                if (is_active) {
                    size_t l = cur.line;
                    for (auto it = file_stack.rbegin(); it != file_stack.rend(); ++it) {
                        if (!it->filename.empty() && it->filename.front() != '<') {
                            l = it->line;
                            break;
                        }
                    }
                    file_stack.push_back({"<__LINE__>", std::to_string(l), 0, cur.line});
                }
            } else {
                auto process_macro_expansion = [&](std::string& exp) {
                    size_t p = 0;
                    while ((p = exp.find("`\\`\"", p)) != std::string::npos) {
                        exp.replace(p, 4, "\\\"");
                        p += 2;
                    }
                    p = 0;
                    while ((p = exp.find("`\\`", p)) != std::string::npos) {
                        exp.replace(p, 3, "`");
                        p += 1;
                    }
                    if (exp.find("`\"") != std::string::npos) {
                        int max_depth = 20;
                        bool changed = true;
                        while (changed && max_depth-- > 0) {
                            changed = false;
                            size_t mp = 0;
                            while ((mp = exp.find('`', mp)) != std::string::npos) {
                                if (mp + 1 < exp.length() && (exp[mp + 1] == '"' || exp[mp + 1] == '`' || exp[mp + 1] == '\\')) {
                                    mp += 2;
                                    continue;
                                }
                                size_t id_start = mp + 1;
                                size_t id_end = id_start;
                                std::string macro_id = "";
                                if (id_start < exp.length() && exp[id_start] == '\\') {
                                    id_end++;
                                    while (id_end < exp.length() && !std::isspace(static_cast<unsigned char>(exp[id_end]))) id_end++;
                                    std::string raw = exp.substr(id_start + 1, id_end - (id_start + 1));
                                    bool pure = !raw.empty();
                                    for (char ch : raw) {
                                        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') { pure = false; break; }
                                    }
                                    macro_id = pure ? raw : ("\\" + raw);
                                } else {
                                    while (id_end < exp.length() && (std::isalnum(static_cast<unsigned char>(exp[id_end])) || exp[id_end] == '_')) id_end++;
                                    macro_id = exp.substr(id_start, id_end - id_start);
                                }
                                if (macro_id.empty()) { mp++; continue; }

                                auto mit = global_macro_defs.find(macro_id);
                                if (mit != global_macro_defs.end()) {
                                    const auto& mdef = mit->second;
                                    if (!mdef.has_args) {
                                        std::string repl = mdef.body;
                                        exp.replace(mp, id_end - mp, repl);
                                        changed = true;
                                        break;
                                    } else {
                                        size_t arg_p = id_end;
                                        while (arg_p < exp.length() && std::isspace(static_cast<unsigned char>(exp[arg_p]))) arg_p++;
                                        if (arg_p < exp.length() && exp[arg_p] == '(') {
                                            int pdepth = 1;
                                            arg_p++;
                                            std::vector<std::string> actuals;
                                            std::string cur_arg = "";
                                            while (arg_p < exp.length() && pdepth > 0) {
                                                if (exp[arg_p] == '(') { pdepth++; cur_arg += exp[arg_p]; }
                                                else if (exp[arg_p] == ')') {
                                                    pdepth--;
                                                    if (pdepth == 0) { actuals.push_back(cur_arg); break; }
                                                    cur_arg += exp[arg_p];
                                                } else if (exp[arg_p] == ',' && pdepth == 1) {
                                                    actuals.push_back(cur_arg);
                                                    cur_arg = "";
                                                } else {
                                                    cur_arg += exp[arg_p];
                                                }
                                                arg_p++;
                                            }
                                            if (pdepth == 0) {
                                                for (auto& a : actuals) {
                                                    while (!a.empty() && std::isspace(static_cast<unsigned char>(a.front()))) a.erase(a.begin());
                                                    while (!a.empty() && std::isspace(static_cast<unsigned char>(a.back()))) a.pop_back();
                                                }
                                                std::string sub = mdef.body;
                                                for (size_t i = 0; i < mdef.args.size(); ++i) {
                                                    const std::string& formal = mdef.args[i];
                                                    std::string act = (i < actuals.size()) ? actuals[i] : (i < mdef.defaults.size() ? mdef.defaults[i] : "");
                                                    size_t q = 0;
                                                    while ((q = sub.find(formal, q)) != std::string::npos) {
                                                        bool left_ok = (q == 0) || (!std::isalnum(static_cast<unsigned char>(sub[q-1])) && sub[q-1] != '_');
                                                        bool right_ok = (q + formal.length() >= sub.length()) || (!std::isalnum(static_cast<unsigned char>(sub[q + formal.length()])) && sub[q + formal.length()] != '_');
                                                        if (left_ok && right_ok) { sub.replace(q, formal.length(), act); q += act.length(); }
                                                        else { q += formal.length(); }
                                                    }
                                                }
                                                exp.replace(mp, (arg_p + 1) - mp, sub);
                                                changed = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                mp = id_end;
                            }
                            if (!changed) {
                                size_t dbl = exp.find("``");
                                if (dbl != std::string::npos) {
                                    exp.erase(dbl, 2);
                                    changed = true;
                                }
                            }
                        }

                        bool in_normal_string = false;
                        for (size_t i = 0; i < exp.length(); ) {
                            if (!in_normal_string && exp[i] == '`' && i + 1 < exp.length() && exp[i + 1] == '"') {
                                exp.replace(i, 2, "\"");
                                i += 1;
                                continue;
                            }
                            if (exp[i] == '\\' && i + 1 < exp.length()) {
                                i += 2;
                                continue;
                            }
                            if (exp[i] == '"') {
                                in_normal_string = !in_normal_string;
                            }
                            i++;
                        }
                    }

                    p = 0;
                    while ((p = exp.find("``", p)) != std::string::npos) {
                        exp.erase(p, 2);
                    }
                };
                if (is_active && global_defines.find(directive) != global_defines.end()) {
                    auto mit = global_macro_defs.find(directive);
                    std::string expanded = global_defines.at(directive);
                    if (mit != global_macro_defs.end() && mit->second.has_args) {
                        const auto& mdef = mit->second;
                        while (std::isspace(peek()) && peek() != '\n') advance();
                        if (peek() != '(') {
                            throw std::runtime_error("Macro `" + directive + " was defined with arguments and requires argument list per IEEE 1800-2023 22.5.1");
                        }
                        advance(); // consume '('
                        std::vector<std::string> actuals;
                        std::string current_arg = "";
                        int paren_depth = 0;
                        int brace_depth = 0;
                        int bracket_depth = 0;
                        bool in_str = false;
                        while (peek() != '\0') {
                            if (peek() == '"' && (current_arg.empty() || current_arg.back() != '\\')) {
                                in_str = !in_str;
                                current_arg += advance();
                            }
                            else if (!in_str && peek() == '(') { paren_depth++; current_arg += advance(); }
                            else if (!in_str && peek() == ')') {
                                if (paren_depth > 0) { paren_depth--; current_arg += advance(); }
                                else { advance(); actuals.push_back(current_arg); break; }
                            }
                            else if (!in_str && peek() == '{') { brace_depth++; current_arg += advance(); }
                            else if (!in_str && peek() == '}') {
                                if (brace_depth > 0) brace_depth--;
                                current_arg += advance();
                            }
                            else if (!in_str && peek() == '[') { bracket_depth++; current_arg += advance(); }
                            else if (!in_str && peek() == ']') {
                                if (bracket_depth > 0) bracket_depth--;
                                current_arg += advance();
                            }
                            else if (!in_str && peek() == ',' && paren_depth == 0 && brace_depth == 0 && bracket_depth == 0) {
                                advance();
                                actuals.push_back(current_arg);
                                current_arg = "";
                            } else {
                                current_arg += advance();
                            }
                        }
                        for (auto& a : actuals) {
                            while (!a.empty() && std::isspace(a.front())) a.erase(a.begin());
                            while (!a.empty() && std::isspace(a.back())) a.pop_back();
                        }
                        if (mdef.args.empty() && actuals.size() == 1 && actuals[0].empty()) {
                            actuals.clear();
                        }
                        if (actuals.size() > mdef.args.size()) {
                            throw std::runtime_error("Too many arguments supplied to macro `" + directive + " per IEEE 1800-2023 22.5.1");
                        }
                        for (size_t i = 0; i < mdef.args.size(); i++) {
                            const std::string& formal = mdef.args[i];
                            std::string actual = "";
                            if (i < actuals.size()) {
                                actual = actuals[i];
                                if (actual.empty() && i < mdef.defaults.size() && !mdef.defaults[i].empty()) {
                                    actual = mdef.defaults[i];
                                }
                            } else {
                                if (i < mdef.defaults.size() && !mdef.defaults[i].empty()) {
                                    actual = mdef.defaults[i];
                                } else {
                                    throw std::runtime_error("Missing required argument '" + formal + "' without default value in macro `" + directive + " per IEEE 1800-2023 22.5.1");
                                }
                            }
                            size_t p = 0;
                            while ((p = expanded.find(formal, p)) != std::string::npos) {
                                bool left_ok = (p == 0) || (!std::isalnum(expanded[p-1]) && expanded[p-1] != '_');
                                bool right_ok = (p + formal.length() >= expanded.length()) || (!std::isalnum(expanded[p + formal.length()]) && expanded[p + formal.length()] != '_');
                                if (left_ok && right_ok) {
                                    expanded.replace(p, formal.length(), actual);
                                    p += actual.length();
                                } else {
                                    p += formal.length();
                                }
                            }
                            }
                            process_macro_expansion(expanded);
                    } else {
                        process_macro_expansion(expanded);
                    }
                    file_stack.push_back({"<macro " + directive + ">", expanded, 0, cur.line});
                } else if (is_active) {
                    while (std::isspace(peek()) && peek() != '\n') advance();
                    if (peek() == '(') {
                        advance();
                        int paren_depth = 0;
                        while (peek() != '\0') {
                            if (peek() == '(') { paren_depth++; advance(); }
                            else if (peek() == ')') {
                                if (paren_depth > 0) { paren_depth--; advance(); }
                                else { advance(); break; }
                            } else {
                                advance();
                            }
                        }
                    }
                }
            }
        } else {
            break;
        }
    }
}

