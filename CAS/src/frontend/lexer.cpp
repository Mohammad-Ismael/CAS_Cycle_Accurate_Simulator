#include "../../include/frontend/lexer.hpp"
#include "../../include/frontend/number_parser.hpp"
#include <cctype>
#include <stdexcept>
#include <fstream>
#include <sstream>
#include <cmath>
#include <functional>

bool Lexer::global_timescale_encountered = false;
uint64_t Lexer::global_timescale_ratio = 1;
std::string Lexer::global_time_unit_str = "1ns";
std::string Lexer::global_time_precision_str = "1ps";
std::string Lexer::global_time_precision_unit = "ps";
std::vector<std::string> Lexer::global_include_dirs;
std::unordered_map<std::string, std::string> Lexer::global_defines;
std::unordered_map<std::string, Lexer::MacroDef> Lexer::global_macro_defs;
std::string Lexer::global_default_nettype = "wire";

Lexer::Lexer(const std::string& filename, const std::string& source, const std::string& base_dir, std::ostream* debug_stream)
    : current_dir(base_dir), debug_out(debug_stream) {
    file_stack.push_back({filename, source, 0, 1});
    if (debug_out) {
        *debug_out << "  [Source Accessed] #1: '" << filename << "' (" << source.size() << " bytes)\n";
    }
}

char Lexer::peek() const {
    if (file_stack.empty()) return '\0';
    const auto& cur = file_stack.back();
    if (cur.cursor >= cur.src.size()) return '\0';
    return cur.src[cur.cursor];
}

char Lexer::peek_next() const {
    if (file_stack.empty()) return '\0';
    const auto& cur = file_stack.back();
    if (cur.cursor + 1 >= cur.src.size()) return '\0';
    return cur.src[cur.cursor + 1];
}

char Lexer::advance() {
    if (file_stack.empty()) return '\0';
    auto& cur = file_stack.back();
    if (cur.cursor >= cur.src.size()) return '\0';
    char c = cur.src[cur.cursor++];
    if (c == '\n') cur.line++;
    return c;
}

std::string Lexer::get_current_location() const {
    if (file_stack.empty()) return "EOF:0";
    return file_stack.back().filename + ":" + std::to_string(file_stack.back().line);
}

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

Token Lexer::next_token_internal() {
    skip_whitespace_and_comments();
    if (file_stack.empty()) return {TokenType::TOKEN_EOF, "", 0, 0, "", 0, 0};

    const std::string cur_file = file_stack.back().filename;
    const size_t cur_line = file_stack.back().line;
    char c = peek();

    // Delimiters
    if (c == '(') { advance(); return {TokenType::TOKEN_LPAREN, "(", 0, 0, cur_file, cur_line, 0}; }
    if (c == ')') { advance(); return {TokenType::TOKEN_RPAREN, ")", 0, 0, cur_file, cur_line, 0}; }
    if (c == '\\') {
        advance();
        std::string ident = "";
        while (peek() != '\0' && !std::isspace(peek())) {
            ident += advance();
        }
        return {TokenType::TOKEN_IDENTIFIER, ident, 0, 0, cur_file, cur_line, 0};
    }
    if (c == '[') {
        advance();
        if (peek() == '*') {
            advance();
            return {TokenType::TOKEN_REP_CONSEC, "[*", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '+') {
            if (!file_stack.empty()) {
                const auto& cur = file_stack.back();
                size_t p = cur.cursor + 1;
                while (p < cur.src.size() && (cur.src[p] == ' ' || cur.src[p] == '\t' || cur.src[p] == '\r' || cur.src[p] == '\n')) p++;
                if (p < cur.src.size() && cur.src[p] == ']') {
                    advance();
                    return {TokenType::TOKEN_REP_CONSEC, "[+", 0, 0, cur_file, cur_line, 0};
                }
            }
        }
        if (peek() == '=') {
            advance();
            return {TokenType::TOKEN_REP_NON_CONSEC, "[=", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '-' && peek_next() == '>') {
            advance(); advance();
            return {TokenType::TOKEN_REP_GOTO, "[->", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_LBRACKET, "[", 0, 0, cur_file, cur_line, 0};
    }
    if (c == ']') { advance(); return {TokenType::TOKEN_RBRACKET, "]", 0, 0, cur_file, cur_line, 0}; }
    if (c == '{') { advance(); return {TokenType::TOKEN_LBRACE, "{", 0, 0, cur_file, cur_line, 0}; }
    if (c == '}') { advance(); return {TokenType::TOKEN_RBRACE, "}", 0, 0, cur_file, cur_line, 0}; }
    if (c == ';') { advance(); return {TokenType::TOKEN_SEMICOLON, ";", 0, 0, cur_file, cur_line, 0}; }
    if (c == ',') { advance(); return {TokenType::TOKEN_COMMA, ",", 0, 0, cur_file, cur_line, 0}; }
    if (c == '.') { advance(); return {TokenType::TOKEN_DOT, ".", 0, 0, cur_file, cur_line, 0}; }
    if (c == '#') {
        advance();
        if (peek() == '#') {
            advance();
            return {TokenType::TOKEN_CYCLE_DELAY, "##", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_HASH, "#", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '@') { advance(); return {TokenType::TOKEN_AT, "@", 0, 0, cur_file, cur_line, 0}; }
    if (c == '?') { advance(); return {TokenType::TOKEN_QUESTION, "?", 0, 0, cur_file, cur_line, 0}; }
    if (c == ':') {
        advance();
        if (peek() == ':') {
            advance();
            return {TokenType::TOKEN_COLON_COLON, "::", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=') {
            advance();
            return {TokenType::TOKEN_COLON_EQ, ":=", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '/' && peek_next() != '/' && peek_next() != '*') {
            advance();
            return {TokenType::TOKEN_COLON_DIV, ":/", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_COLON, ":", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '~') { advance(); return {TokenType::TOKEN_TILDE, "~", 0, 0, cur_file, cur_line, 0}; }
    if (c == '^') {
        advance();
        if (peek() == '=') {
            advance();
            return {TokenType::TOKEN_XOR_EQUAL, "^=", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_XOR, "^", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '+') {
        advance();
        if (peek() == '+') {
            advance();
            return {TokenType::TOKEN_PLUS_PLUS, "++", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=') {
            advance();
            return {TokenType::TOKEN_PLUS_EQUAL, "+=", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == ':') {
            advance();
            return {TokenType::TOKEN_PLUS_COLON, "+:", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_PLUS, "+", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '-') {
        advance();
        if (peek() == '-') {
            advance();
            return {TokenType::TOKEN_MINUS_MINUS, "--", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=') {
            advance();
            return {TokenType::TOKEN_MINUS_EQUAL, "-=", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == ':') {
            advance();
            return {TokenType::TOKEN_MINUS_COLON, "-:", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '>') {
            advance();
            if (peek() == '>') {
                advance();
                return {TokenType::TOKEN_NONBLOCKING_TRIGGER, "->>", 0, 0, cur_file, cur_line, 0};
            }
            return {TokenType::TOKEN_TRIGGER, "->", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_MINUS, "-", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '*') {
        advance();
        if (peek() == '*') { advance(); return {TokenType::TOKEN_POWER, "**", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '>') { advance(); return {TokenType::TOKEN_STAR_ARROW, "*>", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '=') { advance(); return {TokenType::TOKEN_STAR_EQUAL, "*=", 0, 0, cur_file, cur_line, 0}; }
        return {TokenType::TOKEN_STAR, "*", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '/') {
        advance();
        if (peek() == '=') { advance(); return {TokenType::TOKEN_SLASH_EQUAL, "/=", 0, 0, cur_file, cur_line, 0}; }
        return {TokenType::TOKEN_SLASH, "/", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '%') {
        advance();
        if (peek() == '=') { advance(); return {TokenType::TOKEN_PERCENT_EQUAL, "%=", 0, 0, cur_file, cur_line, 0}; }
        return {TokenType::TOKEN_PERCENT, "%", 0, 0, cur_file, cur_line, 0};
    }

    // Multi-character Operators
    if (c == '&') {
        advance();
        if (peek() == '&') { advance(); return {TokenType::TOKEN_LOGICAL_AND, "&&", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '=') { advance(); return {TokenType::TOKEN_AND_EQUAL, "&=", 0, 0, cur_file, cur_line, 0}; }
        return {TokenType::TOKEN_AND, "&", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '|') {
        advance();
        if (peek() == '-' && peek_next() == '>') {
            advance(); advance();
            return {TokenType::TOKEN_OVERLAP_IMP, "|->", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=' && peek_next() == '>') {
            advance(); advance();
            return {TokenType::TOKEN_NON_OVERLAP_IMP, "|=>", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=') { advance(); return {TokenType::TOKEN_OR_EQUAL, "|=", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '|') { advance(); return {TokenType::TOKEN_LOGICAL_OR, "||", 0, 0, cur_file, cur_line, 0}; }
        return {TokenType::TOKEN_OR_BIT, "|", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '!') {
        advance();
        if (peek() == '=') {
            advance();
            if (peek() == '=') {
                advance();
                return {TokenType::TOKEN_CASE_NEQ, "!==", 0, 0, cur_file, cur_line, 0};
            }
            if (peek() == '?') {
                advance();
                return {TokenType::TOKEN_WILD_NEQ, "!=?", 0, 0, cur_file, cur_line, 0};
            }
            return {TokenType::TOKEN_NEQ, "!=", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_NOT, "!", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '=') {
        advance();
        if (peek() == '=') {
            advance();
            if (peek() == '=') {
                advance();
                return {TokenType::TOKEN_CASE_EQ, "===", 0, 0, cur_file, cur_line, 0};
            }
            if (peek() == '?') {
                advance();
                return {TokenType::TOKEN_WILD_EQ, "==?", 0, 0, cur_file, cur_line, 0};
            }
            return {TokenType::TOKEN_EQ, "==", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '>') {
            advance();
            return {TokenType::TOKEN_FAT_ARROW, "=>", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_EQUAL, "=", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '<') {
        advance();
        if (peek() == '-') {
            advance();
            if (peek() == '>') {
                advance();
                return {TokenType::TOKEN_EQUIV, "<->", 0, 0, cur_file, cur_line, 0};
            }
            return {TokenType::TOKEN_LT, "<", 0, 0, cur_file, cur_line, 0};
        }
        if (peek() == '=') { advance(); return {TokenType::TOKEN_LE, "<=", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '<') {
            advance();
            if (peek() == '<') {
                advance();
                if (peek() == '=') { advance(); return {TokenType::TOKEN_ASHL_EQUAL, "<<<=", 0, 0, cur_file, cur_line, 0}; }
                return {TokenType::TOKEN_SHL, "<<<", 0, 0, cur_file, cur_line, 0};
            }
            if (peek() == '=') { advance(); return {TokenType::TOKEN_SHL_EQUAL, "<<=", 0, 0, cur_file, cur_line, 0}; }
            return {TokenType::TOKEN_SHL, "<<", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_LT, "<", 0, 0, cur_file, cur_line, 0};
    }
    if (c == '>') {
        advance();
        if (peek() == '=') { advance(); return {TokenType::TOKEN_GE, ">=", 0, 0, cur_file, cur_line, 0}; }
        if (peek() == '>') {
            advance();
            if (peek() == '>') {
                advance();
                if (peek() == '=') { advance(); return {TokenType::TOKEN_ASHR_EQUAL, ">>>=", 0, 0, cur_file, cur_line, 0}; }
                return {TokenType::TOKEN_ASHR, ">>>", 0, 0, cur_file, cur_line, 0};
            }
            if (peek() == '=') { advance(); return {TokenType::TOKEN_SHR_EQUAL, ">>=", 0, 0, cur_file, cur_line, 0}; }
            return {TokenType::TOKEN_SHR, ">>", 0, 0, cur_file, cur_line, 0};
        }
        return {TokenType::TOKEN_GT, ">", 0, 0, cur_file, cur_line, 0};
    }

    // Unbased literals: '0, '1, 'x, 'z, and unsized based literals: 'b0, 'h0, etc.
    if (c == '\'') {
        if (peek_next() == '0' || peek_next() == '1' || 
            peek_next() == 'x' || peek_next() == 'X' || 
            peek_next() == 'z' || peek_next() == 'Z') {
            advance();
            char lit = advance();
            auto pnum = NumberParser::parse_unbased_literal(lit);
            return {TokenType::TOKEN_NUMBER, pnum.text, pnum.aval, pnum.width, cur_file, cur_line, pnum.bval};
        }
        // Support whitespace after apostrophe in unsized based literal, e.g. ' b 0
        size_t ap_ws = 0;
        char next_c = '\0';
        if (!file_stack.empty()) {
            size_t cur = file_stack.back().cursor + 1;
            const auto& src = file_stack.back().src;
            while (cur + ap_ws < src.size() && (src[cur + ap_ws] == ' ' || src[cur + ap_ws] == '\t')) ap_ws++;
            if (cur + ap_ws < src.size()) next_c = src[cur + ap_ws];
        }
        bool is_based = false;
        if (next_c == 'b' || next_c == 'B' || next_c == 'o' || next_c == 'O' ||
            next_c == 'd' || next_c == 'D' || next_c == 'h' || next_c == 'H') {
            is_based = true;
        } else if (next_c == 's' || next_c == 'S') {
            char after_s = '\0';
            if (!file_stack.empty()) {
                size_t cur = file_stack.back().cursor + 1;
                const auto& src = file_stack.back().src;
                size_t cur2 = cur + ap_ws + 1;
                while (cur2 < src.size() && (src[cur2] == ' ' || src[cur2] == '\t')) cur2++;
                if (cur2 < src.size()) after_s = src[cur2];
            }
            if (after_s == 'b' || after_s == 'B' || after_s == 'o' || after_s == 'O' ||
                after_s == 'd' || after_s == 'D' || after_s == 'h' || after_s == 'H') {
                is_based = true;
            }
        }
        if (is_based) {
            advance(); // consume '\''
            while (peek() == ' ' || peek() == '\t') advance();
            bool is_signed = false;
            if (peek() == 's' || peek() == 'S') {
                is_signed = true;
                advance();
                while (peek() == ' ' || peek() == '\t') advance();
            }
            char base = advance();
            while (peek() == ' ' || peek() == '\t') advance();
            if (peek() == '-') {
                throw std::runtime_error("Sign cannot follow base specification per IEEE 1800-2023 5.7.1");
            }
            std::string digits;
            while (std::isxdigit(peek()) || peek() == '_' || peek() == 'x' || peek() == 'X' || peek() == 'z' || peek() == 'Z' || peek() == '?') {
                if (peek() != '_') digits += peek();
                advance();
            }
            auto pnum = NumberParser::parse_sized_literal(32, is_signed, base, digits);
            Token tok = {TokenType::TOKEN_NUMBER, pnum.text, pnum.aval, pnum.width, cur_file, cur_line, pnum.bval, false, 0.0, pnum.is_signed};
            tok.is_sized = false;
            tok.wide_aval = pnum.wide_aval;
            tok.wide_bval = pnum.wide_bval;
            return tok;
        }
        advance();
        return {TokenType::TOKEN_APOSTROPHE, "'", 0, 0, cur_file, cur_line, 0};
    }

    // Numeric Literals
    if (std::isdigit(c)) {
        std::string num_str;
        while (std::isdigit(peek()) || peek() == '_') {
            char p = advance();
            if (p != '_') num_str += p;
        }

        if (peek() == '.' && (std::isdigit(peek_next()) || peek_next() == '_')) {
            num_str += advance();
            while (std::isdigit(peek()) || peek() == '_') {
                char p = advance();
                if (p != '_') num_str += p;
            }
            if (peek() == 'e' || peek() == 'E') {
                num_str += advance();
                if (peek() == '+' || peek() == '-') num_str += advance();
                while (std::isdigit(peek()) || peek() == '_') {
                    char p = advance();
                    if (p != '_') num_str += p;
                }
            }
            std::string tunit = "";
            if (std::isalpha(peek()) || peek() == '_') {
                while (std::isalpha(peek()) || peek() == '_') tunit += advance();
            }
            double dval = std::stod(num_str);
            uint64_t aval = static_cast<uint64_t>(dval);
            Token tok{TokenType::TOKEN_NUMBER, num_str + tunit, aval, 64, cur_file, cur_line, 0, true, dval};
            if (!tunit.empty()) {
                if (tunit == "fs" || tunit == "ps" || tunit == "ns" ||
                    tunit == "us" || tunit == "ms" || tunit == "s") {
                    tok.is_time_literal = true;
                    tok.time_fs_real = parse_time_fs_real(num_str + tunit);
                    tok.time_fs = static_cast<uint64_t>(std::round(tok.time_fs_real));
                } else {
                    throw std::runtime_error("Invalid numeric literal: '" + num_str + tunit + "' per IEEE 1800-2023 5.7.1");
                }
            }
            return tok;
        }

        if ((peek() == 'e' || peek() == 'E') && (std::isdigit(peek_next()) || peek_next() == '+' || peek_next() == '-')) {
            num_str += advance();
            if (peek() == '+' || peek() == '-') num_str += advance();
            while (std::isdigit(peek()) || peek() == '_') {
                char p = advance();
                if (p != '_') num_str += p;
            }
            std::string tunit = "";
            if (std::isalpha(peek()) || peek() == '_') {
                while (std::isalpha(peek()) || peek() == '_') tunit += advance();
            }
            double dval = std::stod(num_str);
            uint64_t aval = static_cast<uint64_t>(dval);
            Token tok{TokenType::TOKEN_NUMBER, num_str + tunit, aval, 64, cur_file, cur_line, 0, true, dval};
            if (!tunit.empty()) {
                if (tunit == "fs" || tunit == "ps" || tunit == "ns" ||
                    tunit == "us" || tunit == "ms" || tunit == "s") {
                    tok.is_time_literal = true;
                    tok.time_fs_real = parse_time_fs_real(num_str + tunit);
                    tok.time_fs = static_cast<uint64_t>(std::round(tok.time_fs_real));
                } else {
                    throw std::runtime_error("Invalid numeric literal: '" + num_str + tunit + "' per IEEE 1800-2023 5.7.1");
                }
            }
            return tok;
        }

        if (std::isalpha(peek()) || peek() == '_') {
            std::string alnum_part = "";
            while (std::isalnum(peek()) || peek() == '_') alnum_part += advance();
            if (num_str == "1" && alnum_part == "step") {
                return {TokenType::TOKEN_1STEP, "1step", 0, 0, cur_file, cur_line, 0};
            }
            if (alnum_part == "fs" || alnum_part == "ps" || alnum_part == "ns" ||
                alnum_part == "us" || alnum_part == "ms" || alnum_part == "s") {
                uint64_t aval = num_str.empty() ? 0 : std::stoull(num_str);
                double t_fs_real = parse_time_fs_real(num_str + alnum_part);
                Token tok = {TokenType::TOKEN_NUMBER, num_str + alnum_part, aval, 64, cur_file, cur_line, 0};
                tok.is_time_literal = true;
                tok.time_fs_real = t_fs_real;
                tok.time_fs = static_cast<uint64_t>(std::round(t_fs_real));
                return tok;
            }
            throw std::runtime_error("Invalid numeric literal: '" + num_str + alnum_part + "' per IEEE 1800-2023 5.7.1");
        }

        // Sized based literal with optional whitespace between size and apostrophe: e.g. 1 'b x, 32 'd 1
        size_t ws_ahead = 0;
        char ahead_c = '\0';
        if (!file_stack.empty()) {
            size_t cur = file_stack.back().cursor;
            const auto& src = file_stack.back().src;
            while (cur + ws_ahead < src.size() && (src[cur + ws_ahead] == ' ' || src[cur + ws_ahead] == '\t')) ws_ahead++;
            if (cur + ws_ahead < src.size()) ahead_c = src[cur + ws_ahead];
        }

        if (ahead_c == '\'') {
            // Check what follows the apostrophe
            size_t ap_ws = 1;
            char next_c = '\0';
            if (!file_stack.empty()) {
                size_t cur = file_stack.back().cursor + ws_ahead;
                const auto& src = file_stack.back().src;
                while (cur + ap_ws < src.size() && (src[cur + ap_ws] == ' ' || src[cur + ap_ws] == '\t')) ap_ws++;
                if (cur + ap_ws < src.size()) next_c = src[cur + ap_ws];
            }
            bool is_sized_base = false;
            if (last_token_type != TokenType::TOKEN_HASH) {
                if (next_c == 'b' || next_c == 'B' || next_c == 'o' || next_c == 'O' ||
                    next_c == 'd' || next_c == 'D' || next_c == 'h' || next_c == 'H') {
                    is_sized_base = true;
                } else if (next_c == 's' || next_c == 'S') {
                    char after_s = '\0';
                    if (!file_stack.empty()) {
                        size_t cur = file_stack.back().cursor + ws_ahead + ap_ws + 1;
                        const auto& src = file_stack.back().src;
                        while (cur < src.size() && (src[cur] == ' ' || src[cur] == '\t')) cur++;
                        if (cur < src.size()) after_s = src[cur];
                    }
                    if (after_s == 'b' || after_s == 'B' || after_s == 'o' || after_s == 'O' ||
                        after_s == 'd' || after_s == 'D' || after_s == 'h' || after_s == 'H') {
                        is_sized_base = true;
                    }
                }
            }

            if (is_sized_base) {
                while (ws_ahead > 0) { advance(); ws_ahead--; }
                uint32_t width = std::stoul(num_str);
                advance(); // consume '\''
                while (peek() == ' ' || peek() == '\t') advance();
                bool is_signed = false;
                if (peek() == 's' || peek() == 'S') {
                    is_signed = true;
                    advance();
                    while (peek() == ' ' || peek() == '\t') advance();
                }
                char base = advance();
                while (peek() == ' ' || peek() == '\t') advance();
                if (peek() == '-') {
                    throw std::runtime_error("Sign cannot follow base specification per IEEE 1800-2023 5.7.1");
                }
                std::string digits;
                while (std::isxdigit(peek()) || peek() == '_' || peek() == 'x' || peek() == 'X' || peek() == 'z' || peek() == 'Z' || peek() == '?') {
                    if (peek() != '_') digits += peek();
                    advance();
                }

                auto pnum = NumberParser::parse_sized_literal(width, is_signed, base, digits);
                Token tok = {TokenType::TOKEN_NUMBER, pnum.text, pnum.aval, pnum.width, cur_file, cur_line, pnum.bval, false, 0.0, pnum.is_signed};
                tok.wide_aval = std::move(pnum.wide_aval);
                tok.wide_bval = std::move(pnum.wide_bval);
                tok.is_sized = true;
                return tok;
            }
        }

        auto pnum = NumberParser::parse_simple_decimal(num_str);
        return {TokenType::TOKEN_NUMBER, pnum.text, pnum.aval, pnum.width, cur_file, cur_line, pnum.bval, false, 0.0, pnum.is_signed};
    }

    // String Literals
    if (c == '"') {
        advance();
        std::string s;
        while (peek() != '"' && peek() != '\0') {
            if (peek() == '\\') {
                advance();
                char esc = advance();
                if (esc == '\n') {
                    // IEEE 1800-2023 §5.9: backslash-newline is a line continuation
                } else if (esc == '\r') {
                    if (peek() == '\n') advance();
                } else if (esc == 'n') {
                    s += '\n';
                } else if (esc == 't') {
                    s += '\t';
                } else {
                    s += esc;
                }
            } else {
                s += advance();
            }
        }
        if (peek() == '"') advance();
        return {TokenType::TOKEN_STRING, s, 0, 0, cur_file, cur_line, 0};
    }

    // Identifiers and Keywords
    if (std::isalpha(c) || c == '_' || c == '$') {
        std::string ident;
        while (std::isalnum(peek()) || peek() == '_' || peek() == '$') {
            ident += advance();
        }

        if (ident == "module" || ident == "macromodule") {
            design_element_depth++;
            return {TokenType::TOKEN_MODULE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "package") {
            design_element_depth++;
            return {TokenType::TOKEN_PACKAGE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "program") {
            design_element_depth++;
            return {TokenType::TOKEN_PROGRAM, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "endmodule") {
            if (design_element_depth > 0) design_element_depth--;
            return {TokenType::TOKEN_ENDMODULE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "endpackage") {
            if (design_element_depth > 0) design_element_depth--;
            return {TokenType::TOKEN_ENDPACKAGE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "endprogram") {
            if (design_element_depth > 0) design_element_depth--;
            return {TokenType::TOKEN_ENDPROGRAM, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "input") return {TokenType::TOKEN_INPUT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "output") return {TokenType::TOKEN_OUTPUT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "inout") return {TokenType::TOKEN_INOUT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "ref") return {TokenType::TOKEN_REF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "logic") return {TokenType::TOKEN_LOGIC, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "wire") return {TokenType::TOKEN_WIRE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "wand") return {TokenType::TOKEN_WAND, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "wor") return {TokenType::TOKEN_WOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "tri") return {TokenType::TOKEN_TRI, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "reg") return {TokenType::TOKEN_REG, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "integer") return {TokenType::TOKEN_INTEGER, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "signed") return {TokenType::TOKEN_SIGNED, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "unsigned") return {TokenType::TOKEN_UNSIGNED, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "parameter") return {TokenType::TOKEN_PARAMETER, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "localparam") return {TokenType::TOKEN_LOCALPARAM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "defparam") return {TokenType::TOKEN_DEFPARAM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "assign") return {TokenType::TOKEN_ASSIGN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "deassign") return {TokenType::TOKEN_DEASSIGN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "always") return {TokenType::TOKEN_ALWAYS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "always_comb") return {TokenType::TOKEN_ALWAYS_COMB, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "always_ff") return {TokenType::TOKEN_ALWAYS_FF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "always_latch") return {TokenType::TOKEN_ALWAYS_LATCH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "task") return {TokenType::TOKEN_TASK, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endtask") return {TokenType::TOKEN_ENDTASK, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "function") return {TokenType::TOKEN_FUNCTION, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endfunction") return {TokenType::TOKEN_ENDFUNCTION, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "automatic") return {TokenType::TOKEN_AUTOMATIC, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "static") return {TokenType::TOKEN_STATIC, ident, 0, 0, cur_file, cur_line, 0};

        if (ident == "for") return {TokenType::TOKEN_FOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "foreach") return {TokenType::TOKEN_FOREACH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "while") return {TokenType::TOKEN_WHILE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "repeat") return {TokenType::TOKEN_REPEAT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "forever") return {TokenType::TOKEN_FOREVER, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "fork") return {TokenType::TOKEN_FORK, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "join") return {TokenType::TOKEN_JOIN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "join_any") return {TokenType::TOKEN_JOIN_ANY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "join_none") return {TokenType::TOKEN_JOIN_NONE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "disable") return {TokenType::TOKEN_DISABLE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "wait") return {TokenType::TOKEN_WAIT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "event") return {TokenType::TOKEN_EVENT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "typedef") return {TokenType::TOKEN_TYPEDEF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "enum") return {TokenType::TOKEN_ENUM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "struct") return {TokenType::TOKEN_STRUCT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "union") return {TokenType::TOKEN_UNION, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "tagged") return {TokenType::TOKEN_TAGGED, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "packed") return {TokenType::TOKEN_PACKED, ident, 0, 0, cur_file, cur_line, 0};

        if (ident == "or") return {TokenType::TOKEN_GATE_OR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "and") return {TokenType::TOKEN_GATE_AND, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "xor") return {TokenType::TOKEN_GATE_XOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "nand") return {TokenType::TOKEN_GATE_NAND, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "nor") return {TokenType::TOKEN_GATE_NOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "xnor") return {TokenType::TOKEN_GATE_XNOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "not") return {TokenType::TOKEN_GATE_NOT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "buf") return {TokenType::TOKEN_GATE_BUF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "bufif0") return {TokenType::TOKEN_GATE_BUFIF0, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "bufif1") return {TokenType::TOKEN_GATE_BUFIF1, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "notif0") return {TokenType::TOKEN_GATE_NOTIF0, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "notif1") return {TokenType::TOKEN_GATE_NOTIF1, ident, 0, 0, cur_file, cur_line, 0};

        if (ident == "posedge") return {TokenType::TOKEN_POSEDGE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "negedge") return {TokenType::TOKEN_NEGEDGE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "if") return {TokenType::TOKEN_IF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "else") return {TokenType::TOKEN_ELSE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "case") return {TokenType::TOKEN_CASE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "casez") return {TokenType::TOKEN_CASEZ, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "casex") return {TokenType::TOKEN_CASEX, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "randcase") return {TokenType::TOKEN_RANDCASE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endcase") return {TokenType::TOKEN_ENDCASE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "default") return {TokenType::TOKEN_DEFAULT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "begin") return {TokenType::TOKEN_BEGIN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "end") return {TokenType::TOKEN_END, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "initial") return {TokenType::TOKEN_INITIAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "final") return {TokenType::TOKEN_FINAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$display") return {TokenType::TOKEN_DISPLAY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$displayb") return {TokenType::TOKEN_DISPLAYB, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$displayo") return {TokenType::TOKEN_DISPLAYO, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$displayh") return {TokenType::TOKEN_DISPLAYH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$write") return {TokenType::TOKEN_WRITE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$writeb") return {TokenType::TOKEN_WRITEB, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$writeo") return {TokenType::TOKEN_WRITEO, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$writeh") return {TokenType::TOKEN_WRITEH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitor") return {TokenType::TOKEN_MONITOR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitorb") return {TokenType::TOKEN_MONITORB, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitoro") return {TokenType::TOKEN_MONITORO, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitorh") return {TokenType::TOKEN_MONITORH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitoron") return {TokenType::TOKEN_MONITORON, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$monitoroff") return {TokenType::TOKEN_MONITOROFF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$finish") return {TokenType::TOKEN_FINISH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$stop") return {TokenType::TOKEN_STOP, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$fatal") return {TokenType::TOKEN_FATAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$error") return {TokenType::TOKEN_ERROR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$warning") return {TokenType::TOKEN_WARNING, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$info") return {TokenType::TOKEN_INFO, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$exit") return {TokenType::TOKEN_EXIT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$dumpfile") return {TokenType::TOKEN_DUMPFILE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$dumpvars") return {TokenType::TOKEN_DUMPVARS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$") return {TokenType::TOKEN_DOLLAR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "new") return {TokenType::TOKEN_NEW, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "interface") {
            if (!file_stack.empty()) {
                const auto& buf = file_stack.back();
                size_t p = buf.cursor;
                while (p < buf.src.size() && (buf.src[p] == ' ' || buf.src[p] == '\t' || buf.src[p] == '\r' || buf.src[p] == '\n')) p++;
                if (p + 5 <= buf.src.size() && buf.src.compare(p, 5, "class") == 0 && (p + 5 == buf.src.size() || (!std::isalnum(buf.src[p + 5]) && buf.src[p + 5] != '_'))) {
                    // It is 'interface class', not an interface design element
                } else {
                    design_element_depth++;
                }
            } else {
                design_element_depth++;
            }
            return {TokenType::TOKEN_INTERFACE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "endinterface") {
            if (design_element_depth > 0) design_element_depth--;
            return {TokenType::TOKEN_ENDINTERFACE, ident, 0, 0, cur_file, cur_line, 0};
        }
        if (ident == "modport") return {TokenType::TOKEN_MODPORT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "clocking") return {TokenType::TOKEN_CLOCKING, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endclocking") return {TokenType::TOKEN_ENDCLOCKING, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "1step") return {TokenType::TOKEN_1STEP, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "class") return {TokenType::TOKEN_CLASS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endclass") return {TokenType::TOKEN_ENDCLASS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "null") return {TokenType::TOKEN_NULL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "this") return {TokenType::TOKEN_THIS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "bit") return {TokenType::TOKEN_BIT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "return") return {TokenType::TOKEN_RETURN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "break") return {TokenType::TOKEN_BREAK, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "continue") return {TokenType::TOKEN_CONTINUE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "extends") return {TokenType::TOKEN_EXTENDS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "implements") return {TokenType::TOKEN_IMPLEMENTS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "super") return {TokenType::TOKEN_SUPER, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "virtual") return {TokenType::TOKEN_VIRTUAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "extern") return {TokenType::TOKEN_EXTERN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$cast") return {TokenType::TOKEN_CAST, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "rand") return {TokenType::TOKEN_RAND, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "randc") return {TokenType::TOKEN_RANDC, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "constraint") return {TokenType::TOKEN_CONSTRAINT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "dist") return {TokenType::TOKEN_DIST, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "solve") return {TokenType::TOKEN_SOLVE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "before") return {TokenType::TOKEN_BEFORE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "soft") return {TokenType::TOKEN_SOFT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "matches") return {TokenType::TOKEN_MATCHES, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "with") return {TokenType::TOKEN_WITH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "inside") return {TokenType::TOKEN_INSIDE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "covergroup") return {TokenType::TOKEN_COVERGROUP, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endgroup") return {TokenType::TOKEN_ENDGROUP, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "coverpoint") return {TokenType::TOKEN_COVERPOINT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "bins") return {TokenType::TOKEN_BINS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "cross") return {TokenType::TOKEN_CROSS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "real") return {TokenType::TOKEN_REAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "shortreal") return {TokenType::TOKEN_SHORTREAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "property") return {TokenType::TOKEN_PROPERTY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endproperty") return {TokenType::TOKEN_ENDPROPERTY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "randsequence") return {TokenType::TOKEN_RANDSEQUENCE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "sequence") return {TokenType::TOKEN_SEQUENCE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endsequence") return {TokenType::TOKEN_ENDSEQUENCE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "assert") return {TokenType::TOKEN_ASSERT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "assume") return {TokenType::TOKEN_ASSUME, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "expect") return {TokenType::TOKEN_EXPECT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "iff") return {TokenType::TOKEN_IFF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$rose") return {TokenType::TOKEN_ROSE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$fell") return {TokenType::TOKEN_FELL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$stable") return {TokenType::TOKEN_STABLE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$past") return {TokenType::TOKEN_PAST, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "import") return {TokenType::TOKEN_IMPORT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "export") return {TokenType::TOKEN_EXPORT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "pure") return {TokenType::TOKEN_PURE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "context") return {TokenType::TOKEN_CONTEXT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "void") return {TokenType::TOKEN_VOID, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "chandle") return {TokenType::TOKEN_CHANDLE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "semaphore") return {TokenType::TOKEN_SEMAPHORE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "mailbox") return {TokenType::TOKEN_MAILBOX, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "package") return {TokenType::TOKEN_PACKAGE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endpackage") return {TokenType::TOKEN_ENDPACKAGE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "config") return {TokenType::TOKEN_CONFIG, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endconfig") return {TokenType::TOKEN_ENDCONFIG, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "design") return {TokenType::TOKEN_DESIGN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "liblist") return {TokenType::TOKEN_LIBLIST, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "instance") return {TokenType::TOKEN_INSTANCE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "cell") return {TokenType::TOKEN_CELL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "use") return {TokenType::TOKEN_USE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "program") return {TokenType::TOKEN_PROGRAM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endprogram") return {TokenType::TOKEN_ENDPROGRAM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "alias") return {TokenType::TOKEN_ALIAS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "primitive") return {TokenType::TOKEN_PRIMITIVE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endprimitive") return {TokenType::TOKEN_ENDPRIMITIVE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "table") return {TokenType::TOKEN_TABLE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endtable") return {TokenType::TOKEN_ENDTABLE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "specify") return {TokenType::TOKEN_SPECIFY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endspecify") return {TokenType::TOKEN_ENDSPECIFY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "ifnone") return {TokenType::TOKEN_IFNONE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$setup") return {TokenType::TOKEN_SYS_SETUP, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$hold") return {TokenType::TOKEN_SYS_HOLD, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$width") return {TokenType::TOKEN_SYS_WIDTH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$recovery") return {TokenType::TOKEN_SYS_RECOVERY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$dimensions") return {TokenType::TOKEN_SYS_DIMENSIONS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$unpacked_dimensions") return {TokenType::TOKEN_SYS_UNPACKED_DIMENSIONS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$left") return {TokenType::TOKEN_SYS_LEFT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$right") return {TokenType::TOKEN_SYS_RIGHT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$low") return {TokenType::TOKEN_SYS_LOW, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$high") return {TokenType::TOKEN_SYS_HIGH, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$size") return {TokenType::TOKEN_SYS_SIZE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$increment") return {TokenType::TOKEN_SYS_INCREMENT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$typename") return {TokenType::TOKEN_SYS_TYPENAME, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$countones") return {TokenType::TOKEN_SYS_COUNTONES, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$onehot") return {TokenType::TOKEN_SYS_ONEHOT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$onehot0") return {TokenType::TOKEN_SYS_ONEHOT0, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$isunknown") return {TokenType::TOKEN_SYS_ISUNKNOWN, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$clog2") return {TokenType::TOKEN_SYS_CLOG2, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$countbits") return {TokenType::TOKEN_SYS_COUNTBITS, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$sformatf") return {TokenType::TOKEN_SYS_SFORMATF, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "$sformat") return {TokenType::TOKEN_SYS_SFORMAT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "generate") return {TokenType::TOKEN_GENERATE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "endgenerate") return {TokenType::TOKEN_ENDGENERATE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "genvar") return {TokenType::TOKEN_GENVAR, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "unique") return {TokenType::TOKEN_UNIQUE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "unique0") return {TokenType::TOKEN_UNIQUE0, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "priority") return {TokenType::TOKEN_PRIORITY, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "let") return {TokenType::TOKEN_LET, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "untyped") return {TokenType::TOKEN_UNTYPED, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "type") return {TokenType::TOKEN_TYPE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "force") return {TokenType::TOKEN_FORCE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "release") return {TokenType::TOKEN_RELEASE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "macromodule") return {TokenType::TOKEN_MODULE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "do") return {TokenType::TOKEN_DO, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "specparam") return {TokenType::TOKEN_SPECPARAM, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "interconnect") return {TokenType::TOKEN_INTERCONNECT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "nettype") return {TokenType::TOKEN_NETTYPE, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "global") return {TokenType::TOKEN_GLOBAL, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "timeunit") return {TokenType::TOKEN_TIMEUNIT, ident, 0, 0, cur_file, cur_line, 0};
        if (ident == "timeprecision") return {TokenType::TOKEN_TIMEPRECISION, ident, 0, 0, cur_file, cur_line, 0};

        return {TokenType::TOKEN_IDENTIFIER, ident, 0, 0, cur_file, cur_line, 0};
    }

    throw std::runtime_error(cur_file + ":" + std::to_string(cur_line) + ": error: Unknown lexical token '" + c + "'");
}