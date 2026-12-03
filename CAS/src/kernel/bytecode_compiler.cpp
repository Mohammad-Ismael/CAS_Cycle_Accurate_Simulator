#include "../../include/kernel/bytecode.hpp"
#include "../../include/engine.hpp"
#include "../../include/frontend/ast_expr.hpp"
#include "../../include/frontend/ast_stmt.hpp"
#include "../../include/kernel/elaborator.hpp"
#include <algorithm>

struct BytecodeCompiler::CompileContext {
    Engine& engine;
    std::string scope;
    std::vector<BytecodeInst> instructions;
    bool is_pure_2state_64 = true;

    struct LocalSlot {
        uint32_t slot = 0;
        uint32_t width = 32;
        bool is_signed = false;
    };
    std::unordered_map<std::string, LocalSlot> local_slots;
    uint32_t num_locals = 0;

    std::vector<CompiledMemRef> mem_table;
    std::unordered_map<std::string, uint32_t> mem_lookup;

    bool alloc_local(const std::string& name, uint32_t width, bool is_signed, LocalSlot& out) {
        auto it = local_slots.find(name);
        if (it != local_slots.end()) {
            out = it->second;
            return true;
        }
        if (num_locals >= 32) return false;
        out = {num_locals++, width, is_signed};
        local_slots[name] = out;
        return true;
    }

    bool resolve_memory(const std::string& name, uint32_t& out_mem_idx) {
        if (engine.get_queue(name, scope) || engine.get_dynamic_array(name, scope) || engine.get_assoc_array(name, scope)) {
            return false;
        }
        std::string scoped_mem = scope.empty() ? name : (scope + "." + name);
        if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
            engine.net_map.find(scoped_mem) == engine.net_map.end()) {
            std::string cur_s = scope;
            while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + name) == engine.memory_map.end()) {
                auto dot = cur_s.rfind('.');
                cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
            }
            if (!cur_s.empty()) scoped_mem = cur_s + "." + name;
            else if (engine.memory_map.find(name) != engine.memory_map.end()) scoped_mem = name;
        }
        auto mit = engine.memory_map.find(scoped_mem);
        if (mit == engine.memory_map.end()) return false;
        auto lit = mem_lookup.find(scoped_mem);
        if (lit != mem_lookup.end()) {
            out_mem_idx = lit->second;
            return true;
        }
        out_mem_idx = static_cast<uint32_t>(mem_table.size());
        mem_table.push_back({&mit->second, scoped_mem});
        mem_lookup[scoped_mem] = out_mem_idx;
        return true;
    }

    const PackedStructType* find_struct(const std::string& tname) const {
        if (tname.empty()) return nullptr;
        if (!scope.empty()) {
            std::string scoped_t = scope + "." + tname;
            if (engine.struct_types.count(scoped_t)) return &engine.struct_types.at(scoped_t);
        }
        if (engine.struct_types.count(tname)) return &engine.struct_types.at(tname);
        return nullptr;
    }

    bool resolve_nested_member(const PackedStructType* st, const std::string& member_path,
                               uint32_t& out_offset, uint32_t& out_width, bool& out_signed) const {
        if (!st || member_path.empty()) return false;
        const PackedStructType* cur_st = st;
        std::string remaining = member_path;
        uint32_t accum_off = 0;
        while (!remaining.empty() && cur_st) {
            std::string part = remaining;
            std::string next_part;
            auto d_pos = remaining.find('.');
            if (d_pos != std::string::npos) {
                part = remaining.substr(0, d_pos);
                next_part = remaining.substr(d_pos + 1);
            }
            const StructMember* sm = cur_st->get_member(part);
            if (!sm) return false;
            accum_off += sm->offset;
            if (next_part.empty()) {
                out_offset = accum_off;
                out_width = sm->width;
                out_signed = sm->is_signed;
                return true;
            }
            cur_st = find_struct(sm->type_name);
            remaining = next_part;
        }
        return false;
    }
};

typedef bool (*ConstLookupFn)(const Engine&, const std::string&, int64_t&);

static bool eval_const_int(ExpressionNode* expr, int64_t& out, const Engine* engine = nullptr, ConstLookupFn lookup = nullptr);

static bool resolve_dyn_slice_params(ExpressionNode* msb_expr, ExpressionNode* lsb_expr,
                                     bool is_part_select, bool is_plus_colon, bool is_minus_colon,
                                     const VariableDimMetadata* vdm, uint32_t net_width,
                                     uint32_t& out_sw, uint32_t& out_flags, uint64_t& out_imm64,
                                     const Engine* engine = nullptr, ConstLookupFn lookup = nullptr) {
    if (!msb_expr) return false;
    int64_t base_right = 0;
    uint32_t elem_w = 1;
    bool is_desc_range = false;
    if (vdm && !vdm->dimensions.empty()) {
        const auto& dim0 = vdm->dimensions[0];
        base_right = dim0.right;
        is_desc_range = (dim0.left < dim0.right);
        uint32_t dim_sz = static_cast<uint32_t>(dim0.size());
        if (dim_sz > 0 && net_width > dim_sz && (net_width % dim_sz == 0)) {
            elem_w = net_width / dim_sz;
        }
    }
    if (!is_part_select) {
        out_sw = elem_w;
        out_flags = is_desc_range ? 4U : 0U;
        out_imm64 = static_cast<uint64_t>(static_cast<uint32_t>(base_right)) | (static_cast<uint64_t>(elem_w) << 32);
        return true;
    }
    if (!is_plus_colon && !is_minus_colon) return false;
    int64_t sw_val = 0;
    if (!lsb_expr) return false;
    // lsb_expr holds the constant width in +: / -:
    if (!eval_const_int(lsb_expr, sw_val, engine, lookup)) {
        return false;
    }
    if (sw_val <= 0 || sw_val > net_width) return false;
    int64_t base_low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
    out_sw = static_cast<uint32_t>(sw_val);
    out_flags = (is_minus_colon ? 1U : 0U) | 2U; // bit 1 = indexed part-select (+: / -:)
    out_imm64 = static_cast<uint64_t>(static_cast<uint32_t>(base_low)) | (1ULL << 32);
    return true;
}

static bool eval_const_int(ExpressionNode* expr, int64_t& out, const Engine* engine, ConstLookupFn lookup) {
    if (!expr) return false;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_real || num->bval != 0 || !num->wide_aval.empty()) return false;
        out = static_cast<int64_t>(num->aval);
        return true;
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (engine && lookup && id->name.find("::") != std::string::npos) {
            return lookup(*engine, id->name, out);
        }
        return false;
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        int64_t v = 0;
        if (!eval_const_int(un->operand.get(), v, engine, lookup)) return false;
        if (un->op == "-") { out = -v; return true; }
        if (un->op == "+") { out = v; return true; }
        if (un->op == "~") { out = ~v; return true; }
        return false;
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        int64_t l = 0, r = 0;
        if (!eval_const_int(bin->lhs.get(), l, engine, lookup) || !eval_const_int(bin->rhs.get(), r, engine, lookup)) return false;
        if (bin->op == "+") { out = l + r; return true; }
        if (bin->op == "-") { out = l - r; return true; }
        if (bin->op == "*") { out = l * r; return true; }
        if (bin->op == "/" && r != 0) { out = l / r; return true; }
        if (bin->op == "%" && r != 0) { out = l % r; return true; }
        if (bin->op == "<<" && r >= 0 && r < 64) { out = l << r; return true; }
        if (bin->op == ">>" && r >= 0 && r < 64) { out = l >> r; return true; }
        return false;
    }
    if (auto cl = dynamic_cast<Clog2Node*>(expr)) {
        int64_t v = 0;
        if (!eval_const_int(cl->operand.get(), v, engine, lookup)) return false;
        if (v <= 1) { out = 0; return true; }
        uint64_t uv = static_cast<uint64_t>(v) - 1ULL;
        int64_t r = 0;
        while (uv > 0) { uv >>= 1; r++; }
        out = r;
        return true;
    }
    return false;
}

static bool resolve_const_slice(ExpressionNode* msb_expr, ExpressionNode* lsb_expr,
                                bool is_part_select, bool is_plus_colon, bool is_minus_colon,
                                const VariableDimMetadata* vdm, uint32_t net_width,
                                uint32_t& out_lsb, uint32_t& out_width,
                                const Engine* engine = nullptr, ConstLookupFn lookup = nullptr) {
    int64_t base_low = 0;
    uint32_t elem_w = 1;
    if (vdm && !vdm->dimensions.empty()) {
        base_low = vdm->dimensions[0].low();
        uint32_t dim_sz = static_cast<uint32_t>(vdm->dimensions[0].size());
        if (dim_sz > 0 && net_width > dim_sz && (net_width % dim_sz == 0)) {
            elem_w = net_width / dim_sz;
        }
    }
    if (!is_part_select) {
        int64_t idx = 0;
        if (!eval_const_int(msb_expr, idx, engine, lookup)) return false;
        if (elem_w > 1 && vdm && !vdm->dimensions.empty()) {
            const auto& dim0 = vdm->dimensions[0];
            int64_t off = (dim0.left >= dim0.right) ? (idx - dim0.right) : (dim0.right - idx);
            if (off < 0) return false;
            out_lsb = static_cast<uint32_t>(off * elem_w);
            out_width = elem_w;
        } else if (vdm && !vdm->dimensions.empty()) {
            const auto& dim0 = vdm->dimensions[0];
            int64_t rel = (dim0.left >= dim0.right) ? (idx - dim0.right) : (dim0.right - idx);
            if (rel < 0) return false;
            out_lsb = static_cast<uint32_t>(rel);
            out_width = 1;
        } else {
            int64_t rel = idx - base_low;
            if (rel < 0) return false;
            out_lsb = static_cast<uint32_t>(rel);
            out_width = 1;
        }
        return true;
    }
    int64_t m = 0, l = 0;
    if (!eval_const_int(msb_expr, m, engine, lookup) || !eval_const_int(lsb_expr, l, engine, lookup)) return false;
    if (is_plus_colon) {
        if (l <= 0) return false;
        int64_t rel = m - base_low;
        if (rel < 0) return false;
        out_lsb = static_cast<uint32_t>(rel);
        out_width = static_cast<uint32_t>(l);
        return true;
    }
    if (is_minus_colon) {
        if (l <= 0) return false;
        int64_t rel = (m - (l - 1)) - base_low;
        if (rel < 0) return false;
        out_lsb = static_cast<uint32_t>(rel);
        out_width = static_cast<uint32_t>(l);
        return true;
    }
    if (m < l) std::swap(m, l);
    if (elem_w > 1 && vdm && !vdm->dimensions.empty()) {
        const auto& dim0 = vdm->dimensions[0];
        int64_t off_l = (dim0.left >= dim0.right) ? (l - dim0.right) : (dim0.right - l);
        int64_t off_m = (dim0.left >= dim0.right) ? (m - dim0.right) : (dim0.right - m);
        if (off_l > off_m) std::swap(off_l, off_m);
        if (off_l < 0) return false;
        out_lsb = static_cast<uint32_t>(off_l * elem_w);
        out_width = static_cast<uint32_t>((off_m - off_l + 1) * elem_w);
    } else {
        int64_t rel = l - base_low;
        if (rel < 0) return false;
        out_lsb = static_cast<uint32_t>(rel);
        out_width = static_cast<uint32_t>(m - l + 1);
    }
    return out_width > 0;
}

static LogicVal make_unbased_logicval(char ch, uint32_t width) {
    uint32_t w = (width > 0) ? width : 1;
    uint64_t a = (ch == '1' || ch == 'x' || ch == 'X') ? ~0ULL : 0ULL;
    uint64_t b = (ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z') ? ~0ULL : 0ULL;
    LogicVal lv(w, a, b, false);
    if (w > 64) {
        size_t words = (w + 63) / 64;
        lv.wide_aval.assign(words, a);
        lv.wide_bval.assign(words, b);
    }
    lv.is_unbased = true;
    lv.unbased_char = ch;
    lv.mask();
    return lv;
}

static bool is_unbased_number(ExpressionNode* e) {
    auto n = dynamic_cast<NumberNode*>(e);
    return n && n->is_unbased;
}

bool BytecodeCompiler::compile_node(ExpressionNode* node, CompileContext& ctx, uint32_t& out_width, bool& out_signed, uint32_t hint_width) {
    if (!node) return false;

    if (auto id = dynamic_cast<IdentifierNode*>(node)) {
        auto lit = ctx.local_slots.find(id->name);
        if (lit != ctx.local_slots.end()) {
            out_width = lit->second.width;
            out_signed = lit->second.is_signed;
            if (out_width > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::LOAD_LOCAL, lit->second.slot, out_width);
            return true;
        }
        uint32_t net_id = id->cached_net_id;
        if (!id->is_bound || net_id == UINT32_MAX || net_id >= ctx.engine.netlist.size()) {
            if (!ctx.engine.is_excluded_from_net_binding(id->name, ctx.scope)) {
                size_t raw_nid = ctx.engine.get_net_id(ctx.scope, id->name);
                if (raw_nid != (size_t)-1) {
                    size_t canon = ctx.engine.get_canonical_net_id(raw_nid);
                    if (canon < ctx.engine.netlist.size()) {
                        net_id = static_cast<uint32_t>(canon);
                    }
                }
            }
            if (net_id == UINT32_MAX || net_id >= ctx.engine.netlist.size()) {
                auto lookup_const = [&](const std::string& key, LogicVal& out_cv) -> bool {
                    auto it_pv = ctx.engine.param_val_map.find(key);
                    if (it_pv != ctx.engine.param_val_map.end()) { out_cv = it_pv->second; return true; }
                    auto it_pm = ctx.engine.param_map.find(key);
                    if (it_pm != ctx.engine.param_map.end()) { out_cv = LogicVal::make_known(32, it_pm->second); return true; }
                    auto it_ec = ctx.engine.enum_constant_map.find(key);
                    if (it_ec != ctx.engine.enum_constant_map.end()) { out_cv = it_ec->second; return true; }
                    return false;
                };
                LogicVal cv;
                bool found_const = false;
                if (id->name.find("::") != std::string::npos) {
                    if (lookup_const(id->name, cv)) found_const = true;
                }
                if (found_const && !cv.is_real && !cv.is_string && !cv.is_unpacked && cv.width > 0) {
                    out_width = cv.width;
                    out_signed = cv.is_signed;
                    if (cv.bval != 0 || !cv.wide_bval.empty() || out_width > 64) {
                        ctx.is_pure_2state_64 = false;
                    }
                    ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, out_width, out_signed ? 1 : 0, cv.aval, std::move(cv));
                    return true;
                }
                return false;
            }
        }
        const auto& net = ctx.engine.netlist[net_id];
        if (net.type_name == "real" || net.type_name == "shortreal") {
            return false;
        }
        out_width = net.width;
        out_signed = net.is_signed;
        if (out_width > 64) {
            ctx.is_pure_2state_64 = false;
        }
        ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, net_id, out_width);
        return true;
    }

    if (auto num = dynamic_cast<NumberNode*>(node)) {
        if (num->is_real) return false;
        if (num->is_unbased) {
            uint32_t w = (hint_width > 0) ? hint_width : 1;
            out_width = w;
            out_signed = false;
            LogicVal const_val = make_unbased_logicval(num->unbased_char, w);
            if (const_val.bval != 0 || !const_val.wide_bval.empty() || w > 64) {
                ctx.is_pure_2state_64 = false;
            }
            ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, w, 0, const_val.aval, std::move(const_val));
            return true;
        }
        out_width = num->width;
        out_signed = num->is_signed;
        if (num->bval != 0 || out_width > 64) {
            ctx.is_pure_2state_64 = false;
        }
        LogicVal const_val(out_width, num->aval, num->bval, out_signed);
        if (!num->wide_aval.empty()) {
            const_val.wide_aval = num->wide_aval;
            const_val.wide_bval = num->wide_bval;
            const_val.mask();
        }
        ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, out_width, out_signed ? 1 : 0, num->aval, const_val);
        return true;
    }

    if (auto un = dynamic_cast<UnaryOpNode*>(node)) {
        uint32_t op_w = 0;
        bool op_s = false;
        if (!compile_node(un->operand.get(), ctx, op_w, op_s)) return false;

        BytecodeInst inst;
        inst.arg0 = op_w;
        inst.arg1 = op_s ? 1 : 0;
        if (un->op == "~") {
            inst.op = Opcode::BIT_NOT;
            out_width = op_w;
            out_signed = op_s;
        } else if (un->op == "!") {
            inst.op = Opcode::NOT;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "-") {
            inst.op = Opcode::NEG;
            out_width = op_w;
            out_signed = true;
        } else if (un->op == "+") {
            out_width = op_w;
            out_signed = op_s;
            return true;
        } else if (un->op == "&") {
            inst.op = Opcode::RED_AND;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "~&") {
            inst.op = Opcode::RED_NAND;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "|") {
            inst.op = Opcode::RED_OR;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "~|") {
            inst.op = Opcode::RED_NOR;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "^") {
            inst.op = Opcode::RED_XOR;
            out_width = 1;
            out_signed = false;
        } else if (un->op == "~^" || un->op == "^~") {
            inst.op = Opcode::RED_XNOR;
            out_width = 1;
            out_signed = false;
        } else {
            return false;
        }
        ctx.instructions.push_back(inst);
        return true;
    }

    if (auto bin = dynamic_cast<BinaryOpNode*>(node)) {
        uint32_t lw = 0, rw = 0;
        bool ls = false, rs = false;
        if (is_unbased_number(bin->lhs.get()) && !is_unbased_number(bin->rhs.get())) {
            // Compile RHS first to know sibling width, then rewind? No, stack order matters!
            // Instead, compile RHS into temp context or evaluate width? Easiest: compile RHS into a temp CompileContext to get rw, then compile LHS with rw, then append RHS!
            CompileContext rhs_ctx{ctx.engine, ctx.scope, {}, ctx.is_pure_2state_64};
            if (!compile_node(bin->rhs.get(), rhs_ctx, rw, rs, hint_width)) return false;
            if (!compile_node(bin->lhs.get(), ctx, lw, ls, rw)) return false;
            ctx.is_pure_2state_64 = ctx.is_pure_2state_64 && rhs_ctx.is_pure_2state_64;
            ctx.instructions.insert(ctx.instructions.end(),
                                    std::make_move_iterator(rhs_ctx.instructions.begin()),
                                    std::make_move_iterator(rhs_ctx.instructions.end()));
        } else {
            if (!compile_node(bin->lhs.get(), ctx, lw, ls, hint_width)) return false;
            uint32_t r_hint = is_unbased_number(bin->rhs.get()) ? lw : hint_width;
            if (!compile_node(bin->rhs.get(), ctx, rw, rs, r_hint)) return false;
        }

        bool expr_signed = ls && rs;
        BytecodeInst inst;
        inst.arg0 = std::max(lw, rw);
        inst.arg1 = expr_signed ? 1 : 0;

        if (bin->op == "+") {
            inst.op = Opcode::ADD;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "-") {
            inst.op = Opcode::SUB;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "*") {
            inst.op = Opcode::MUL;
            out_width = std::min(64U, lw + rw);
            out_signed = expr_signed;
        } else if (bin->op == "/") {
            inst.op = Opcode::DIV;
            out_width = lw;
            out_signed = expr_signed;
        } else if (bin->op == "%") {
            inst.op = Opcode::MOD;
            out_width = lw;
            out_signed = expr_signed;
        } else if (bin->op == "&") {
            inst.op = Opcode::AND;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "|") {
            inst.op = Opcode::OR;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "^") {
            inst.op = Opcode::XOR;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "~^" || bin->op == "^~") {
            inst.op = Opcode::XNOR;
            out_width = std::max(lw, rw);
            out_signed = expr_signed;
        } else if (bin->op == "<<") {
            inst.op = Opcode::SHL;
            out_width = lw;
            out_signed = ls;
        } else if (bin->op == ">>") {
            inst.op = Opcode::SHR;
            out_width = lw;
            out_signed = ls;
        } else if (bin->op == ">>>") {
            inst.op = Opcode::SRA;
            inst.arg0 = lw;
            inst.arg1 = ls ? 1 : 0;
            out_width = lw;
            out_signed = ls;
        } else if (bin->op == "==") {
            inst.op = Opcode::EQ;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "!=") {
            inst.op = Opcode::NE;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "===") {
            inst.op = Opcode::CASE_EQ;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "!==") {
            inst.op = Opcode::CASE_NE;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "<") {
            inst.op = Opcode::LT;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "<=") {
            inst.op = Opcode::LE;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == ">") {
            inst.op = Opcode::GT;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == ">=") {
            inst.op = Opcode::GE;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "&&") {
            inst.op = Opcode::LOGIC_AND;
            out_width = 1;
            out_signed = false;
        } else if (bin->op == "||") {
            inst.op = Opcode::LOGIC_OR;
            out_width = 1;
            out_signed = false;
        } else {
            return false;
        }
        ctx.instructions.push_back(inst);
        return true;
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(node)) {
        uint32_t cw = 0, tw = 0, fw = 0;
        bool cs = false, ts = false, fs = false;
        if (!compile_node(tern->condition.get(), ctx, cw, cs, 1)) return false;
        if (is_unbased_number(tern->true_expr.get()) && !is_unbased_number(tern->false_expr.get())) {
            CompileContext f_ctx{ctx.engine, ctx.scope, {}, ctx.is_pure_2state_64};
            if (!compile_node(tern->false_expr.get(), f_ctx, fw, fs, hint_width)) return false;
            if (!compile_node(tern->true_expr.get(), ctx, tw, ts, fw > 0 ? fw : hint_width)) return false;
            ctx.is_pure_2state_64 = ctx.is_pure_2state_64 && f_ctx.is_pure_2state_64;
            ctx.instructions.insert(ctx.instructions.end(),
                                    std::make_move_iterator(f_ctx.instructions.begin()),
                                    std::make_move_iterator(f_ctx.instructions.end()));
        } else {
            if (!compile_node(tern->true_expr.get(), ctx, tw, ts, hint_width)) return false;
            uint32_t f_hint = is_unbased_number(tern->false_expr.get()) ? (tw > 0 ? tw : hint_width) : hint_width;
            if (!compile_node(tern->false_expr.get(), ctx, fw, fs, f_hint)) return false;
        }

        out_width = std::max(tw, fw);
        out_signed = ts && fs;
        BytecodeInst inst;
        inst.op = Opcode::TERNARY_MUX;
        inst.arg0 = out_width;
        inst.arg1 = out_signed ? 1 : 0;
        ctx.instructions.push_back(inst);
        return true;
    }

    if (auto cat = dynamic_cast<ConcatNode*>(node)) {
        if (cat->has_select) return false;
        if (cat->elements.empty()) return false;
        uint32_t total_w = 0;
        for (auto& elem : cat->elements) {
            uint32_t ew = 0;
            bool es = false;
            if (!compile_node(elem.get(), ctx, ew, es)) return false;
            total_w += ew;
        }
        out_width = total_w;
        out_signed = false;
        if (total_w > 64) {
            ctx.is_pure_2state_64 = false;
        }
        BytecodeInst inst;
        inst.op = Opcode::CONCAT;
        inst.arg0 = static_cast<uint32_t>(cat->elements.size());
        inst.arg1 = total_w;
        ctx.instructions.push_back(inst);
        return true;
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(node)) {
        auto find_vdm_for_name = [&](const std::string& name, uint32_t cached_nid, bool is_bound) -> const VariableDimMetadata* {
            auto find_vdm = [&](const std::string& k) -> const VariableDimMetadata* {
                auto it = ctx.engine.var_dimensions.find(k);
                return (it != ctx.engine.var_dimensions.end()) ? &it->second : nullptr;
            };
            size_t orig_nid = (is_bound && cached_nid != UINT32_MAX) ? cached_nid : ctx.engine.get_net_id(ctx.scope, name);
            if (orig_nid != (size_t)-1 && orig_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(orig_nid);
                if (nid < ctx.engine.netlist.size()) {
                    if (auto* v = find_vdm(ctx.engine.netlist[nid].name)) return v;
                }
                if (auto* v = find_vdm(ctx.engine.netlist[orig_nid].name)) return v;
            }
            if (!ctx.scope.empty()) {
                if (auto* v = find_vdm(ctx.scope + "." + name)) return v;
            }
            return find_vdm(name);
        };

        auto const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
            auto it_pv = e.param_val_map.find(k);
            if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                out_v = static_cast<int64_t>(it_pv->second.aval);
                return true;
            }
            auto it_pm = e.param_map.find(k);
            if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
            auto it_ec = e.enum_constant_map.find(k);
            if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                out_v = static_cast<int64_t>(it_ec->second.aval);
                return true;
            }
            return false;
        };
        auto apply_slice_on_top = [&](uint32_t top_w, ExpressionNode* msb_e, ExpressionNode* lsb_e,
                                      bool is_ps, bool is_pc, bool is_mc, const VariableDimMetadata* vdm,
                                      uint32_t& res_w) -> bool {
            uint32_t lsb = 0, sw = 0;
            if (resolve_const_slice(msb_e, lsb_e, is_ps, is_pc, is_mc, vdm, top_w, lsb, sw, &ctx.engine, +const_lookup)) {
                if (sw > 64) ctx.is_pure_2state_64 = false;
                ctx.instructions.emplace_back(Opcode::EXTRACT_SLICE, sw, lsb);
                res_w = sw;
                return true;
            }
            uint32_t dyn_sw = 0, dyn_flags = 0; uint64_t dyn_imm = 0;
            if (resolve_dyn_slice_params(msb_e, lsb_e, is_ps, is_pc, is_mc, vdm, top_w, dyn_sw, dyn_flags, dyn_imm, &ctx.engine, +const_lookup)) {
                uint32_t iw = 0; bool is = false;
                if (!compile_node(msb_e, ctx, iw, is)) return false;
                if (is) dyn_flags |= 8U;
                if (dyn_sw > 64) ctx.is_pure_2state_64 = false;
                ctx.instructions.emplace_back(Opcode::EXTRACT_DYN_SLICE, dyn_sw, dyn_flags, dyn_imm);
                res_w = dyn_sw;
                return true;
            }
            return false;
        };

        if (idx->index_expr) {
            if (!idx->extra_indices.empty() || idx->has_bit_select) return false;
            size_t depth = 1;
            const IndexSelectNode* root = dynamic_cast<const IndexSelectNode*>(idx->index_expr.get());
            while (root && root->index_expr) {
                depth += 1 + root->extra_indices.size();
                root = dynamic_cast<const IndexSelectNode*>(root->index_expr.get());
            }
            if (root) depth += root->extra_indices.size();
            const VariableDimMetadata* root_vdm = root ? find_vdm_for_name(root->name, root->cached_net_id, root->is_bound) : nullptr;
            VariableDimMetadata sub_vdm;
            const VariableDimMetadata* sub_ptr = nullptr;
            if (root_vdm && depth < root_vdm->dimensions.size()) {
                sub_vdm.dimensions.push_back(root_vdm->dimensions[depth]);
                sub_ptr = &sub_vdm;
            }
            uint32_t bw = 0; bool bs = false;
            if (!compile_node(idx->index_expr.get(), ctx, bw, bs)) return false;
            uint32_t rw = 0;
            if (!apply_slice_on_top(bw, idx->msb_expr.get(), idx->lsb_expr.get(), idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon, sub_ptr, rw)) {
                return false;
            }
            out_width = rw;
            out_signed = false;
            return true;
        }

        uint32_t cur_w = 0;
        const VariableDimMetadata* vdm = nullptr;
        uint32_t mem_idx = UINT32_MAX;
        if (!idx->is_part_select && idx->msb_expr && ctx.resolve_memory(idx->name, mem_idx)) {
            if (!idx->extra_indices.empty()) return false;
            uint32_t aw = 0; bool as = false;
            if (!compile_node(idx->msb_expr.get(), ctx, aw, as)) return false;
            MemoryArray* mptr = ctx.mem_table[mem_idx].ptr;
            cur_w = mptr->word_width;
            if (cur_w > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::LOAD_MEM_WORD, mem_idx, as ? 1U : 0U);
        } else {
            size_t orig_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX) ? idx->cached_net_id : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (orig_nid == (size_t)-1 || orig_nid >= ctx.engine.netlist.size()) return false;
            size_t nid = ctx.engine.get_canonical_net_id(orig_nid);
            if (nid >= ctx.engine.netlist.size()) return false;
            const auto& net = ctx.engine.netlist[nid];
            if (net.type_name == "real" || net.type_name == "shortreal") return false;
            std::string scoped_mem = ctx.scope.empty() ? idx->name : (ctx.scope + "." + idx->name);
            if (ctx.engine.memory_map.count(scoped_mem) || ctx.engine.memory_map.count(idx->name)) return false;

            auto find_vdm = [&](const std::string& k) -> const VariableDimMetadata* {
                auto it = ctx.engine.var_dimensions.find(k);
                return (it != ctx.engine.var_dimensions.end()) ? &it->second : nullptr;
            };
            vdm = find_vdm(net.name);
            if (!vdm) vdm = find_vdm(ctx.engine.netlist[orig_nid].name);
            if (!vdm && !ctx.scope.empty()) vdm = find_vdm(ctx.scope + "." + idx->name);
            if (!idx->extra_indices.empty() && (!vdm || vdm->dimensions.size() < 1 + idx->extra_indices.size())) {
                return false;
            }
            if (net.width > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(nid), net.width);
            if (!apply_slice_on_top(net.width, idx->msb_expr.get(), idx->lsb_expr.get(), idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon, vdm, cur_w)) {
                return false;
            }
        }

        for (size_t ei = 0; ei < idx->extra_indices.size(); ++ei) {
            VariableDimMetadata sub_vdm;
            const VariableDimMetadata* sub_ptr = nullptr;
            if (vdm && (ei + 1) < vdm->dimensions.size()) {
                sub_vdm.dimensions.push_back(vdm->dimensions[ei + 1]);
                sub_ptr = &sub_vdm;
            }
            if (!apply_slice_on_top(cur_w, idx->extra_indices[ei].get(), nullptr, false, false, false, sub_ptr, cur_w)) {
                return false;
            }
        }

        if (idx->has_bit_select && idx->bit_msb_expr) {
            if (idx->is_part_select && (idx->is_plus_colon || idx->is_minus_colon)) return false;
            bool is_ps = (idx->bit_lsb_expr != nullptr);
            bool bit_pc = !idx->is_part_select && idx->is_plus_colon;
            bool bit_mc = !idx->is_part_select && idx->is_minus_colon;
            VariableDimMetadata bit_vdm;
            const VariableDimMetadata* bit_ptr = nullptr;
            size_t bit_dim = 1 + idx->extra_indices.size();
            if (vdm && bit_dim < vdm->dimensions.size()) {
                bit_vdm.dimensions.push_back(vdm->dimensions[bit_dim]);
                bit_ptr = &bit_vdm;
            }
            if (!apply_slice_on_top(cur_w, idx->bit_msb_expr.get(), idx->bit_lsb_expr.get(), is_ps, bit_pc, bit_mc, bit_ptr, cur_w)) {
                return false;
            }
        }

        out_width = cur_w;
        out_signed = false;
        return true;
    }

    if (auto mem = dynamic_cast<MemberAccessNode*>(node)) {
        auto find_struct_type = [&](const Net& n, const std::string& vname) -> const PackedStructType* {
            std::string tname = n.type_name;
            if (tname.empty()) {
                auto it = ctx.engine.var_to_struct_type.find(n.name);
                if (it != ctx.engine.var_to_struct_type.end()) tname = it->second;
                else if (!ctx.scope.empty()) {
                    auto it2 = ctx.engine.var_to_struct_type.find(ctx.scope + "." + vname);
                    if (it2 != ctx.engine.var_to_struct_type.end()) tname = it2->second;
                }
                if (tname.empty()) {
                    auto it3 = ctx.engine.var_to_struct_type.find(vname);
                    if (it3 != ctx.engine.var_to_struct_type.end()) tname = it3->second;
                }
            }
            if (tname.empty()) return nullptr;
            std::string scoped_t = ctx.scope.empty() ? tname : (ctx.scope + "." + tname);
            if (ctx.engine.struct_types.count(scoped_t)) return &ctx.engine.struct_types.at(scoped_t);
            if (ctx.engine.struct_types.count(tname)) return &ctx.engine.struct_types.at(tname);
            return nullptr;
        };

        auto mem_const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
            auto it_pv = e.param_val_map.find(k);
            if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                out_v = static_cast<int64_t>(it_pv->second.aval);
                return true;
            }
            auto it_pm = e.param_map.find(k);
            if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
            auto it_ec = e.enum_constant_map.find(k);
            if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                out_v = static_cast<int64_t>(it_ec->second.aval);
                return true;
            }
            return false;
        };
        if (mem->index_expr) {
            int64_t idx_val = 0;
            if (!eval_const_int(mem->index_expr.get(), idx_val, &ctx.engine, +mem_const_lookup)) {
                size_t base_nid = ctx.engine.get_net_id(ctx.scope, mem->var_name);
                if (base_nid != (size_t)-1) {
                    base_nid = ctx.engine.get_canonical_net_id(base_nid);
                    const auto& net = ctx.engine.netlist[base_nid];
                    if (const PackedStructType* st = find_struct_type(net, mem->var_name)) {
                        if (const StructMember* sm = st->get_member(mem->member_name)) {
                            uint32_t elem_w = st->total_width;
                            uint32_t m_off = sm->offset;
                            uint32_t m_w = sm->width;
                            bool m_s = sm->is_signed;
                            if (mem->has_member_select) {
                                uint32_t sub_lsb = 0, sub_w = 0;
                                if (!resolve_const_slice(mem->member_msb_expr.get(), mem->member_lsb_expr.get(), mem->is_part_select, mem->is_plus_colon, mem->is_minus_colon, nullptr, m_w, sub_lsb, sub_w, &ctx.engine, +mem_const_lookup)) {
                                    return false;
                                }
                                m_off += sub_lsb;
                                m_w = sub_w;
                                m_s = false;
                            }
                            int64_t base_right = 0;
                            bool is_desc = false;
                            auto vit = ctx.engine.var_dimensions.find(net.name);
                            if (vit != ctx.engine.var_dimensions.end() && !vit->second.dimensions.empty()) {
                                const auto& dim0 = vit->second.dimensions[0];
                                base_right = dim0.right;
                                is_desc = (dim0.left < dim0.right);
                            }
                            ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(base_nid), net.width);
                            uint32_t iw = 0; bool is = false;
                            if (is_desc) {
                                ctx.instructions.emplace_back(Opcode::PUSH_CONST_U64, 32U, static_cast<uint64_t>(base_right));
                                if (!compile_node(mem->index_expr.get(), ctx, iw, is)) return false;
                                ctx.instructions.emplace_back(Opcode::SUB, 32U);
                            } else {
                                if (!compile_node(mem->index_expr.get(), ctx, iw, is)) return false;
                                if (base_right != 0) {
                                    ctx.instructions.emplace_back(Opcode::PUSH_CONST_U64, 32U, static_cast<uint64_t>(base_right));
                                    ctx.instructions.emplace_back(Opcode::SUB, 32U);
                                }
                            }
                            if (elem_w != 1) {
                                ctx.instructions.emplace_back(Opcode::PUSH_CONST_U64, 32U, static_cast<uint64_t>(elem_w));
                                ctx.instructions.emplace_back(Opcode::MUL, 32U);
                            }
                            if (m_off != 0) {
                                ctx.instructions.emplace_back(Opcode::PUSH_CONST_U64, 32U, static_cast<uint64_t>(m_off));
                                ctx.instructions.emplace_back(Opcode::ADD, 32U);
                            }
                            if (net.width > 64 || m_w > 64) ctx.is_pure_2state_64 = false;
                            ctx.instructions.emplace_back(Opcode::EXTRACT_DYN_SLICE, m_w, 0U, (1ULL << 32));
                            out_width = m_w;
                            out_signed = m_s;
                            return true;
                        }
                    }
                }
                return false;
            }
            std::string idx_name = mem->var_name + "[" + std::to_string(idx_val) + "]." + mem->member_name;
            size_t idx_nid = ctx.engine.get_net_id(ctx.scope, idx_name);
            if (idx_nid != (size_t)-1) {
                idx_nid = ctx.engine.get_canonical_net_id(idx_nid);
                const auto& net = ctx.engine.netlist[idx_nid];
                if (net.type_name == "real" || net.type_name == "shortreal") return false;
                if (!mem->has_member_select) {
                    out_width = net.width;
                    out_signed = net.is_signed;
                    if (out_width > 64) ctx.is_pure_2state_64 = false;
                    ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(idx_nid), out_width);
                    return true;
                }
                uint32_t lsb = 0, sw = 0;
                if (!resolve_const_slice(mem->member_msb_expr.get(), mem->member_lsb_expr.get(), mem->is_part_select, mem->is_plus_colon, mem->is_minus_colon, nullptr, net.width, lsb, sw, &ctx.engine, +mem_const_lookup)) {
                    return false;
                }
                if (net.width > 64 || sw > 64) ctx.is_pure_2state_64 = false;
                ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(idx_nid), net.width);
                ctx.instructions.emplace_back(Opcode::EXTRACT_SLICE, sw, lsb);
                out_width = sw;
                out_signed = false;
                return true;
            }
            size_t base_nid = ctx.engine.get_net_id(ctx.scope, mem->var_name);
            if (base_nid != (size_t)-1) {
                base_nid = ctx.engine.get_canonical_net_id(base_nid);
                const auto& net = ctx.engine.netlist[base_nid];
                if (const PackedStructType* st = find_struct_type(net, mem->var_name)) {
                    if (const StructMember* sm = st->get_member(mem->member_name)) {
                        uint32_t elem_w = st->total_width;
                        int64_t elem_off = idx_val * static_cast<int64_t>(elem_w);
                        auto vit = ctx.engine.var_dimensions.find(net.name);
                        if (vit != ctx.engine.var_dimensions.end() && !vit->second.dimensions.empty()) {
                            const auto& dim0 = vit->second.dimensions[0];
                            int64_t rel = (dim0.left >= dim0.right) ? (idx_val - dim0.right) : (dim0.right - idx_val);
                            if (rel < 0) return false;
                            elem_off = rel * static_cast<int64_t>(elem_w);
                        }
                        if (elem_off < 0 || static_cast<uint64_t>(elem_off) + sm->offset + sm->width > net.width) return false;
                        uint32_t m_off = static_cast<uint32_t>(elem_off) + sm->offset;
                        uint32_t m_w = sm->width;
                        bool m_s = sm->is_signed;
                        if (mem->has_member_select) {
                            uint32_t sub_lsb = 0, sub_w = 0;
                            if (!resolve_const_slice(mem->member_msb_expr.get(), mem->member_lsb_expr.get(), mem->is_part_select, mem->is_plus_colon, mem->is_minus_colon, nullptr, m_w, sub_lsb, sub_w, &ctx.engine, +mem_const_lookup)) {
                                return false;
                            }
                            m_off += sub_lsb;
                            m_w = sub_w;
                            m_s = false;
                        }
                        if (net.width > 64 || m_w > 64) ctx.is_pure_2state_64 = false;
                        ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(base_nid), net.width);
                        ctx.instructions.emplace_back(Opcode::EXTRACT_SLICE, m_w, m_off);
                        out_width = m_w;
                        out_signed = m_s;
                        return true;
                    }
                }
            }
            return false;
        }
        if (mem->is_bound && mem->cached_net_id != UINT32_MAX && mem->cached_net_id < ctx.engine.netlist.size() && !mem->has_member_select) {
            const auto& net = ctx.engine.netlist[mem->cached_net_id];
            if (net.type_name == "real" || net.type_name == "shortreal") return false;
            out_width = net.width;
            out_signed = net.is_signed;
            if (out_width > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, mem->cached_net_id, out_width);
            return true;
        }
        std::string full_name = mem->var_name + "." + mem->member_name;
        size_t full_nid = ctx.engine.get_net_id(ctx.scope, full_name);
        if (full_nid != (size_t)-1) {
            full_nid = ctx.engine.get_canonical_net_id(full_nid);
            const auto& net = ctx.engine.netlist[full_nid];
            if (net.type_name == "real" || net.type_name == "shortreal") return false;
            if (!mem->has_member_select) {
                out_width = net.width;
                out_signed = net.is_signed;
                if (out_width > 64) ctx.is_pure_2state_64 = false;
                ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(full_nid), out_width);
                return true;
            }
            uint32_t lsb = 0, sw = 0;
            if (!resolve_const_slice(mem->member_msb_expr.get(), mem->member_lsb_expr.get(), mem->is_part_select, mem->is_plus_colon, mem->is_minus_colon, nullptr, net.width, lsb, sw, &ctx.engine, +mem_const_lookup)) {
                return false;
            }
            if (net.width > 64 || sw > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(full_nid), net.width);
            ctx.instructions.emplace_back(Opcode::EXTRACT_SLICE, sw, lsb);
            out_width = sw;
            out_signed = false;
            return true;
        }
        size_t base_nid = ctx.engine.get_net_id(ctx.scope, mem->var_name);
        if (base_nid != (size_t)-1) {
            base_nid = ctx.engine.get_canonical_net_id(base_nid);
            const auto& net = ctx.engine.netlist[base_nid];
            if (const PackedStructType* st = find_struct_type(net, mem->var_name)) {
                const StructMember* sm = st->get_member(mem->member_name);
                    if (sm) {
                        uint32_t m_off = sm->offset;
                        uint32_t m_w = sm->width;
                        bool m_s = sm->is_signed;
                        if (mem->has_member_select) {
                            uint32_t sub_lsb = 0, sub_w = 0;
                            if (!resolve_const_slice(mem->member_msb_expr.get(), mem->member_lsb_expr.get(), mem->is_part_select, mem->is_plus_colon, mem->is_minus_colon, nullptr, m_w, sub_lsb, sub_w, &ctx.engine, +mem_const_lookup)) {
                                return false;
                            }
                            m_off += sub_lsb;
                            m_w = sub_w;
                            m_s = false;
                        }
                        if (net.width > 64 || m_w > 64) ctx.is_pure_2state_64 = false;
                        ctx.instructions.emplace_back(Opcode::PUSH_NET_VAL, static_cast<uint32_t>(base_nid), net.width);
                        ctx.instructions.emplace_back(Opcode::EXTRACT_SLICE, m_w, m_off);
                        out_width = m_w;
                        out_signed = m_s;
                        return true;
                    }
                }
            }
        return false;
    }

    if (auto rep = dynamic_cast<ReplicateNode*>(node)) {
        auto rep_const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
            auto it_pv = e.param_val_map.find(k);
            if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                out_v = static_cast<int64_t>(it_pv->second.aval);
                return true;
            }
            auto it_pm = e.param_map.find(k);
            if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
            auto it_ec = e.enum_constant_map.find(k);
            if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                out_v = static_cast<int64_t>(it_ec->second.aval);
                return true;
            }
            return false;
        };
        int64_t cnt = 0;
        if (!eval_const_int(rep->count_expr.get(), cnt, &ctx.engine, +rep_const_lookup) || cnt <= 0 || cnt > 256) return false;
        uint32_t uw = 0; bool us = false;
        if (!compile_node(rep->target_expr.get(), ctx, uw, us)) return false;
        uint32_t total_w = uw * static_cast<uint32_t>(cnt);
        if (total_w > 64) ctx.is_pure_2state_64 = false;
        if (cnt > 1) {
            ctx.instructions.emplace_back(Opcode::REPLICATE, static_cast<uint32_t>(cnt));
        }
        out_width = total_w;
        out_signed = false;
        return true;
    }

    if (auto cl = dynamic_cast<Clog2Node*>(node)) {
        auto cl_const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
            auto it_pv = e.param_val_map.find(k);
            if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                out_v = static_cast<int64_t>(it_pv->second.aval);
                return true;
            }
            auto it_pm = e.param_map.find(k);
            if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
            auto it_ec = e.enum_constant_map.find(k);
            if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                out_v = static_cast<int64_t>(it_ec->second.aval);
                return true;
            }
            return false;
        };
        int64_t cv = 0;
        if (eval_const_int(cl, cv, &ctx.engine, +cl_const_lookup)) {
            out_width = 32;
            out_signed = true;
            ctx.instructions.emplace_back(Opcode::PUSH_CONST_U64, 32U, static_cast<uint64_t>(cv));
            return true;
        }
        return false;
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(node)) {
        auto sc_const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
            auto it_pv = e.param_val_map.find(k);
            if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                out_v = static_cast<int64_t>(it_pv->second.aval);
                return true;
            }
            auto it_pm = e.param_map.find(k);
            if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
            auto it_ec = e.enum_constant_map.find(k);
            if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                out_v = static_cast<int64_t>(it_ec->second.aval);
                return true;
            }
            return false;
        };
        uint32_t ew = 0; bool es = false;
        if (!compile_node(scast->expr.get(), ctx, ew, es)) return false;
        uint32_t tw = ew;
        bool ts = es;
        if (scast->kind == CastKind::SIZE) {
            if (scast->target_width > 0) tw = scast->target_width;
            else if (scast->size_expr) {
                int64_t cw = 0;
                if (!eval_const_int(scast->size_expr.get(), cw, &ctx.engine, +sc_const_lookup) || cw <= 0) return false;
                tw = static_cast<uint32_t>(cw);
            } else return false;
        } else if (scast->kind == CastKind::SIGNED) {
            ts = true;
        } else if (scast->kind == CastKind::UNSIGNED) {
            ts = false;
        } else if (scast->kind == CastKind::TYPE) {
            if (scast->target_width > 0) tw = scast->target_width;
            else {
                std::string scoped_t = ctx.scope.empty() ? scast->target_type_name : (ctx.scope + "." + scast->target_type_name);
                if (ctx.engine.struct_types.count(scoped_t)) tw = ctx.engine.struct_types.at(scoped_t).total_width;
                else if (ctx.engine.struct_types.count(scast->target_type_name)) tw = ctx.engine.struct_types.at(scast->target_type_name).total_width;
                else if (scast->target_type_name == "int" || scast->target_type_name == "integer") { tw = 32; ts = true; }
                else return false;
            }
        }
        if (tw > 64) ctx.is_pure_2state_64 = false;
        ctx.instructions.emplace_back(Opcode::CAST, tw, ts ? 1 : 0);
        out_width = tw;
        out_signed = ts;
        return true;
    }

    if (auto cast = dynamic_cast<CastNode*>(node)) {
        if (cast->width == 0) return false;
        uint32_t ew = 0; bool es = false;
        if (!compile_node(cast->expr.get(), ctx, ew, es)) return false;
        if (cast->width > 64) ctx.is_pure_2state_64 = false;
        ctx.instructions.emplace_back(Opcode::CAST, cast->width, cast->is_signed ? 1 : 0);
        out_width = cast->width;
        out_signed = cast->is_signed;
        return true;
    }

    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(node)) {
        if (ucat->elements.empty()) return false;
        if (ucat->elements.size() == 1) {
            if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                if (pm->member_name == "default" && pm->value && hint_width > 0) {
                    if (is_unbased_number(pm->value.get())) {
                        return compile_node(pm->value.get(), ctx, out_width, out_signed, hint_width);
                    }
                    uint32_t ew = 0; bool es = false;
                    if (!compile_node(pm->value.get(), ctx, ew, es)) return false;
                    if (ew > 0 && hint_width % ew == 0) {
                        uint32_t cnt = hint_width / ew;
                        if (cnt > 1 && cnt <= 256) {
                            if (hint_width > 64) ctx.is_pure_2state_64 = false;
                            ctx.instructions.emplace_back(Opcode::REPLICATE, cnt);
                            out_width = hint_width;
                            out_signed = false;
                            return true;
                        } else if (cnt == 1) {
                            out_width = ew;
                            out_signed = es;
                            return true;
                        }
                    }
                    return false;
                }
                return false;
            }
        }
        uint32_t elem_hint = (hint_width > 0 && hint_width % ucat->elements.size() == 0)
                             ? (hint_width / static_cast<uint32_t>(ucat->elements.size()))
                             : 0;
        uint32_t total_w = 0;
        for (const auto& elem : ucat->elements) {
            if (!elem || dynamic_cast<PatternMemberNode*>(elem.get())) return false;
            uint32_t ew = 0; bool es = false;
            if (!compile_node(elem.get(), ctx, ew, es, elem_hint)) return false;
            total_w += ew;
        }
        out_width = total_w;
        out_signed = false;
        if (total_w > 64) ctx.is_pure_2state_64 = false;
        ctx.instructions.emplace_back(Opcode::CONCAT, static_cast<uint32_t>(ucat->elements.size()), total_w);
        return true;
    }

    return false;
}

CompiledExpr BytecodeCompiler::compile(ExpressionNode* expr, const std::string& scope, Engine& engine, uint32_t target_width, bool target_signed) {
    CompiledExpr res;
    if (!expr) return res;

    CompileContext ctx{engine, scope, {}, true};
    uint32_t out_w = 0;
    bool out_s = false;
    if (compile_node(expr, ctx, out_w, out_s, target_width)) {
        ctx.instructions.emplace_back(Opcode::DONE);
        res.instructions = std::move(ctx.instructions);
        res.mem_table = std::move(ctx.mem_table);
        res.num_locals = ctx.num_locals;
        res.is_compiled = true;
        if (target_width > 64) {
            ctx.is_pure_2state_64 = false;
        }
        res.is_pure_2state_64 = ctx.is_pure_2state_64;
        res.result_width = out_w;
        res.result_signed = out_s;
    }
    return res;
}

bool BytecodeCompiler::compile_statements(const std::vector<std::unique_ptr<StatementNode>>& stmts, CompileContext& ctx) {
    for (const auto& s : stmts) {
        if (!compile_statement(s.get(), ctx)) return false;
    }
    return true;
}

bool BytecodeCompiler::compile_statement(StatementNode* stmt, CompileContext& ctx) {
    if (!stmt) return true;

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        return compile_statements(blk->statements, ctx);
    }

    auto compile_net_assign = [&](bool is_nba, const std::string& lhs_name, bool is_bound, uint32_t cached_net_id,
                                ExpressionNode* rhs, ExpressionNode* bit_idx, ExpressionNode* bit_lsb,
                                bool is_plus_colon, bool is_minus_colon) -> bool {
        Opcode slice_op = is_nba ? Opcode::NBA_NET_SLICE : Opcode::STORE_NET_SLICE;
        if (!is_bound || cached_net_id == UINT32_MAX || cached_net_id >= ctx.engine.netlist.size()) {
            if (!ctx.engine.is_excluded_from_net_binding(lhs_name, ctx.scope)) {
                size_t raw_nid = ctx.engine.get_net_id(ctx.scope, lhs_name);
                if (raw_nid != (size_t)-1) {
                    size_t canon = ctx.engine.get_canonical_net_id(raw_nid);
                    if (canon < ctx.engine.netlist.size()) {
                        cached_net_id = static_cast<uint32_t>(canon);
                    }
                }
            }
        }
        if (cached_net_id == UINT32_MAX || cached_net_id >= ctx.engine.netlist.size()) {
            auto dot = lhs_name.rfind('.');
            if (dot != std::string::npos && !bit_idx && !bit_lsb) {
                std::string var_n = lhs_name.substr(0, dot);
                std::string mem_n = lhs_name.substr(dot + 1);
                size_t base_nid = ctx.engine.get_net_id(ctx.scope, var_n);
                if (base_nid != (size_t)-1) {
                    base_nid = ctx.engine.get_canonical_net_id(base_nid);
                    const auto& base_net = ctx.engine.netlist[base_nid];
                    if (!base_net.has_procedural_assign) {
                        std::string tname = base_net.type_name;
                        if (tname.empty()) {
                            auto vit = ctx.engine.var_to_struct_type.find(base_net.name);
                            if (vit != ctx.engine.var_to_struct_type.end()) tname = vit->second;
                        }
                        const PackedStructType* st = nullptr;
                        if (!tname.empty()) {
                            std::string scoped_t = ctx.scope.empty() ? tname : (ctx.scope + "." + tname);
                            if (ctx.engine.struct_types.count(scoped_t)) st = &ctx.engine.struct_types.at(scoped_t);
                            else if (ctx.engine.struct_types.count(tname)) st = &ctx.engine.struct_types.at(tname);
                        }
                        if (st) {
                            if (const StructMember* sm = st->get_member(mem_n)) {
                                uint32_t rhs_w = 0; bool rhs_s = false;
                                if (!compile_node(rhs, ctx, rhs_w, rhs_s, sm->width)) return false;
                                if (base_net.width > 64) ctx.is_pure_2state_64 = false;
                                ctx.instructions.emplace_back(slice_op, static_cast<uint32_t>(base_nid), sm->width, static_cast<uint64_t>(sm->offset));
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        const auto& target_net = ctx.engine.netlist[cached_net_id];
        if (target_net.has_procedural_assign) return false;

        if (bit_idx || bit_lsb) {
            const VariableDimMetadata* vdm = nullptr;
            auto vit = ctx.engine.var_dimensions.find(target_net.name);
            if (vit != ctx.engine.var_dimensions.end()) vdm = &vit->second;
            uint32_t lsb = 0, sw = 0;
            auto net_const_lookup = [](const Engine& e, const std::string& k, int64_t& out_v) -> bool {
                auto it_pv = e.param_val_map.find(k);
                if (it_pv != e.param_val_map.end() && !it_pv->second.is_real && !it_pv->second.is_string && it_pv->second.bval == 0 && it_pv->second.wide_aval.empty()) {
                    out_v = static_cast<int64_t>(it_pv->second.aval);
                    return true;
                }
                auto it_pm = e.param_map.find(k);
                if (it_pm != e.param_map.end()) { out_v = static_cast<int64_t>(it_pm->second); return true; }
                auto it_ec = e.enum_constant_map.find(k);
                if (it_ec != e.enum_constant_map.end() && it_ec->second.bval == 0) {
                    out_v = static_cast<int64_t>(it_ec->second.aval);
                    return true;
                }
                return false;
            };
            if (resolve_const_slice(bit_idx, bit_lsb, bit_lsb != nullptr, is_plus_colon, is_minus_colon, vdm, target_net.width, lsb, sw, &ctx.engine, +net_const_lookup)) {
                uint32_t rhs_w = 0; bool rhs_s = false;
                if (!compile_node(rhs, ctx, rhs_w, rhs_s, sw)) return false;
                if (target_net.width > 64) ctx.is_pure_2state_64 = false;
                ctx.instructions.emplace_back(slice_op, cached_net_id, sw, static_cast<uint64_t>(lsb));
                return true;
            }
            uint32_t dyn_sw = 0, dyn_flags = 0; uint64_t dyn_imm = 0;
            if (resolve_dyn_slice_params(bit_idx, bit_lsb, bit_lsb != nullptr, is_plus_colon, is_minus_colon, vdm, target_net.width, dyn_sw, dyn_flags, dyn_imm, &ctx.engine, +net_const_lookup)) {
                uint32_t iw = 0; bool is = false;
                if (!compile_node(bit_idx, ctx, iw, is)) return false;
                if (is) dyn_flags |= 8U;
                uint32_t rhs_w = 0; bool rhs_s = false;
                if (!compile_node(rhs, ctx, rhs_w, rhs_s, dyn_sw)) return false;
                if (target_net.width > 64 || dyn_sw > 64) ctx.is_pure_2state_64 = false;
                Opcode dyn_op = is_nba ? Opcode::NBA_NET_DYN_SLICE : Opcode::STORE_NET_DYN_SLICE;
                uint32_t packed_arg1 = (dyn_sw & 0xFFFFU) | ((dyn_flags & 0xFFFFU) << 16);
                ctx.instructions.emplace_back(dyn_op, cached_net_id, packed_arg1, dyn_imm);
                return true;
            }
            return false;
        }

        uint32_t rhs_w = 0; bool rhs_s = false;
        if (!compile_node(rhs, ctx, rhs_w, rhs_s, target_net.width)) return false;
        if (target_net.width > 64) {
            ctx.is_pure_2state_64 = false;
        }
        Opcode op = is_nba
            ? ((ctx.is_pure_2state_64 && target_net.width <= 64) ? Opcode::NBA_NET_U64 : Opcode::NBA_NET_VAL)
            : ((ctx.is_pure_2state_64 && target_net.width <= 64) ? Opcode::STORE_NET_U64 : Opcode::STORE_NET_VAL);
        ctx.instructions.emplace_back(op, cached_net_id, target_net.width, target_net.is_signed ? 1 : 0);
        return true;
    };

    if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
        if (ba->op != "=" || ba->lhs_targets.size() != 1 || !ba->lhs_target_exprs.empty()) return false;
        if (ba->bit_idx2 || ba->bit_lsb2 || !ba->extra_indices.empty()) return false;
        if (ba->stream_lhs || ba->intra_delay > 0 || ba->has_intra_event) return false;
        const std::string& lhs_name = ba->lhs_targets[0];
        auto lit = ctx.local_slots.find(lhs_name);
        if (lit != ctx.local_slots.end() && !ba->bit_idx && !ba->bit_lsb) {
            uint32_t rhs_w = 0; bool rhs_s = false;
            if (!compile_node(ba->rhs.get(), ctx, rhs_w, rhs_s, lit->second.width)) return false;
            if (lit->second.width > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::STORE_LOCAL, lit->second.slot, lit->second.width, lit->second.is_signed ? 1ULL : 0ULL);
            return true;
        }
        return compile_net_assign(false, lhs_name, ba->is_bound, ba->cached_net_id,
                                ba->rhs.get(), ba->bit_idx.get(), ba->bit_lsb.get(),
                                ba->is_plus_colon, ba->is_minus_colon);
    }

    if (auto vdecl = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        if (vdecl->is_queue || vdecl->is_dynamic_array || vdecl->is_associative_array ||
            vdecl->is_class_handle || vdecl->is_covergroup_handle || vdecl->is_chandle ||
            vdecl->is_semaphore || vdecl->is_mailbox || vdecl->is_virtual_interface ||
            vdecl->is_unpacked_array || vdecl->is_static ||
            vdecl->type_name == "real" || vdecl->type_name == "shortreal" || vdecl->type_name == "string") {
            return false;
        }
        CompileContext::LocalSlot slot;
        if (!ctx.alloc_local(vdecl->var_name, vdecl->width, vdecl->is_signed, slot)) return false;
        if (vdecl->init_expr) {
            uint32_t rw = 0; bool rs = false;
            if (!compile_node(vdecl->init_expr.get(), ctx, rw, rs, vdecl->width)) return false;
        } else {
            bool is_2state = (vdecl->type_name == "int" || vdecl->type_name == "bit" ||
                              vdecl->type_name == "byte" || vdecl->type_name == "shortint" ||
                              vdecl->type_name == "longint");
            LogicVal init_v = make_unbased_logicval(is_2state ? '0' : 'x', vdecl->width);
            if (!is_2state || vdecl->width > 64) ctx.is_pure_2state_64 = false;
            ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, vdecl->width, vdecl->is_signed ? 1U : 0U, init_v.aval, std::move(init_v));
        }
        if (vdecl->width > 64) ctx.is_pure_2state_64 = false;
        ctx.instructions.emplace_back(Opcode::STORE_LOCAL, slot.slot, vdecl->width, vdecl->is_signed ? 1ULL : 0ULL);
        return true;
    }

    if (auto fl = dynamic_cast<ForStatementNode*>(stmt)) {
        if (fl->init_stmt && !compile_statement(fl->init_stmt.get(), ctx)) return false;
        size_t cond_pc = ctx.instructions.size();
        uint32_t cw = 0; bool cs = false;
        if (!compile_node(fl->condition.get(), ctx, cw, cs, 1)) return false;
        size_t j_exit = ctx.instructions.size();
        ctx.instructions.emplace_back(Opcode::JUMP_IF_ZERO, 0);
        if (!compile_statements(fl->body, ctx)) return false;
        if (fl->step_stmt && !compile_statement(fl->step_stmt.get(), ctx)) return false;
        size_t back_pc = ctx.instructions.size();
        int32_t back_off = static_cast<int32_t>(cond_pc) - static_cast<int32_t>(back_pc);
        ctx.instructions.emplace_back(Opcode::JUMP, static_cast<uint32_t>(back_off));
        ctx.instructions[j_exit].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j_exit);
        return true;
    }

    if (auto ma = dynamic_cast<MemAssignNode*>(stmt)) {
        if (ma->intra_delay > 0 || ma->has_intra_event) return false;
        if (ctx.engine.get_queue(ma->mem_name, ctx.scope) ||
            ctx.engine.get_dynamic_array(ma->mem_name, ctx.scope) ||
            ctx.engine.get_assoc_array(ma->mem_name, ctx.scope)) {
            return false;
        }
        uint32_t mem_idx = UINT32_MAX;
        if (ctx.resolve_memory(ma->mem_name, mem_idx)) {
            MemoryArray* mptr = ctx.mem_table[mem_idx].ptr;
            if (mptr->is_real) return false;

            uint32_t aw = 0; bool as = false;
            if (!compile_node(ma->addr_expr.get(), ctx, aw, as)) return false;

            if (!ma->has_member_select && ma->member_name.empty()) {
                uint32_t rw = 0; bool rs = false;
                if (!compile_node(ma->rhs.get(), ctx, rw, rs, mptr->word_width)) return false;
                if (mptr->word_width > 64) ctx.is_pure_2state_64 = false;
                Opcode op = ma->is_non_blocking ? Opcode::NBA_MEM_WORD : Opcode::STORE_MEM_WORD;
                ctx.instructions.emplace_back(op, mem_idx, as ? 1U : 0U, 0ULL);
                return true;
            }
            uint32_t lsb = 0, sw = 0;
            if (!ma->member_name.empty()) {
                std::string tname;
                const std::string& scoped_m = ctx.mem_table[mem_idx].scoped_name;
                if (ctx.engine.var_to_struct_type.count(scoped_m)) tname = ctx.engine.var_to_struct_type.at(scoped_m);
                else if (ctx.engine.var_to_struct_type.count(ma->mem_name)) tname = ctx.engine.var_to_struct_type.at(ma->mem_name);
                const PackedStructType* st = ctx.find_struct(tname);
                if (!st) {
                    std::string first_part = ma->member_name;
                    auto dp = first_part.find('.');
                    if (dp != std::string::npos) first_part = first_part.substr(0, dp);
                    for (const auto& pair : ctx.engine.struct_types) {
                        if (pair.second.get_member(first_part) && mptr->word_width > 0 && pair.second.total_width == mptr->word_width) {
                            st = &pair.second;
                            break;
                        }
                    }
                }
                bool ms = false;
                if (!ctx.resolve_nested_member(st, ma->member_name, lsb, sw, ms)) return false;
                if (ma->has_member_select) {
                    uint32_t sub_lsb = 0, sub_sw = 0;
                    bool plus_c = ma->is_indexed_part_select && ma->is_plus_colon;
                    bool minus_c = ma->is_indexed_part_select && !ma->is_plus_colon;
                    if (!resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(), ma->is_part_select, plus_c, minus_c, nullptr, sw, sub_lsb, sub_sw)) {
                        return false;
                    }
                    lsb += sub_lsb;
                    sw = sub_sw;
                }
            } else if (ma->has_member_select) {
                bool plus_c = ma->is_indexed_part_select && ma->is_plus_colon;
                bool minus_c = ma->is_indexed_part_select && !ma->is_plus_colon;
                if (!resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(), ma->is_part_select, plus_c, minus_c, nullptr, mptr->word_width, lsb, sw)) {
                    return false;
                }
            } else {
                return false;
            }
            uint32_t rw = 0; bool rs = false;
            if (!compile_node(ma->rhs.get(), ctx, rw, rs, sw)) return false;
            if (mptr->word_width > 64 || sw > 64) ctx.is_pure_2state_64 = false;
            Opcode op = ma->is_non_blocking ? Opcode::NBA_MEM_SLICE : Opcode::STORE_MEM_SLICE;
            uint32_t packed_arg1 = (sw & 0xFFFFU) | ((as ? 1U : 0U) << 16);
            ctx.instructions.emplace_back(op, mem_idx, packed_arg1, static_cast<uint64_t>(lsb));
            return true;
        }

        // Packed array net fallback: mem[addr] or mem[addr].field or mem[addr][msb:lsb]
        size_t nid = ctx.engine.get_net_id(ctx.scope, ma->mem_name);
        if (nid == (size_t)-1) return false;
        nid = ctx.engine.get_canonical_net_id(nid);
        if (nid >= ctx.engine.netlist.size()) return false;
        const auto& target_net = ctx.engine.netlist[nid];
        if (target_net.has_procedural_assign || target_net.type_name == "real" || target_net.type_name == "shortreal") return false;

        const VariableDimMetadata* vdm = nullptr;
        auto vit = ctx.engine.var_dimensions.find(target_net.name);
        if (vit != ctx.engine.var_dimensions.end()) vdm = &vit->second;
        else if (!ctx.scope.empty()) {
            vit = ctx.engine.var_dimensions.find(ctx.scope + "." + ma->mem_name);
            if (vit != ctx.engine.var_dimensions.end()) vdm = &vit->second;
        }
        int64_t base_right = 0;
        uint32_t elem_w = 1;
        bool is_desc = false;
        if (vdm && !vdm->dimensions.empty()) {
            const auto& dim0 = vdm->dimensions[0];
            base_right = dim0.right;
            is_desc = (dim0.left < dim0.right);
            uint32_t dim_sz = static_cast<uint32_t>(dim0.size());
            if (dim_sz > 0 && target_net.width > dim_sz && (target_net.width % dim_sz == 0)) {
                elem_w = target_net.width / dim_sz;
            }
        }

        uint32_t sub_lsb = 0, sw = elem_w;
        bool has_sub_offset = false;
        if (!ma->member_name.empty()) {
            std::string tname = target_net.type_name;
            if (tname.empty() && ctx.engine.var_to_struct_type.count(target_net.name)) {
                tname = ctx.engine.var_to_struct_type.at(target_net.name);
            }
            const PackedStructType* st = ctx.find_struct(tname);
            bool ms = false;
            if (!ctx.resolve_nested_member(st, ma->member_name, sub_lsb, sw, ms)) return false;
            has_sub_offset = true;
            if (ma->has_member_select) {
                uint32_t ss_lsb = 0, ss_w = 0;
                bool plus_c = ma->is_indexed_part_select && ma->is_plus_colon;
                bool minus_c = ma->is_indexed_part_select && !ma->is_plus_colon;
                if (!resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(), ma->is_part_select, plus_c, minus_c, nullptr, sw, ss_lsb, ss_w)) {
                    return false;
                }
                sub_lsb += ss_lsb;
                sw = ss_w;
            }
        } else if (ma->has_member_select) {
            bool plus_c = ma->is_indexed_part_select && ma->is_plus_colon;
            bool minus_c = ma->is_indexed_part_select && !ma->is_plus_colon;
            if (!resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(), ma->is_part_select, plus_c, minus_c, nullptr, elem_w, sub_lsb, sw)) {
                return false;
            }
            has_sub_offset = true;
        }

        uint32_t aw = 0; bool as = false;
        if (!compile_node(ma->addr_expr.get(), ctx, aw, as)) return false;
        uint32_t dyn_flags = 0;
        uint64_t dyn_imm = 0;
        if (has_sub_offset) {
            if (is_desc) return false;
            if (base_right != 0) {
                LogicVal br_v(32, static_cast<uint64_t>(base_right), 0, true);
                ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, 32, 1, br_v.aval, br_v);
                ctx.instructions.emplace_back(Opcode::SUB, 32, 1);
            }
            if (elem_w > 1) {
                LogicVal ew_v(32, elem_w, 0, false);
                ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, 32, 0, ew_v.aval, ew_v);
                ctx.instructions.emplace_back(Opcode::MUL, 32, 0);
            }
            if (sub_lsb > 0) {
                LogicVal sl_v(32, sub_lsb, 0, false);
                ctx.instructions.emplace_back(Opcode::PUSH_CONST_VAL, 32, 0, sl_v.aval, sl_v);
                ctx.instructions.emplace_back(Opcode::ADD, 32, 0);
            }
            dyn_flags = as ? 8U : 0U;
            dyn_imm = (1ULL << 32);
        } else {
            dyn_flags = (is_desc ? 4U : 0U) | (as ? 8U : 0U);
            dyn_imm = static_cast<uint64_t>(static_cast<uint32_t>(base_right)) | (static_cast<uint64_t>(elem_w) << 32);
        }

        uint32_t rw = 0; bool rs = false;
        if (!compile_node(ma->rhs.get(), ctx, rw, rs, sw)) return false;
        if (target_net.width > 64 || sw > 64) ctx.is_pure_2state_64 = false;
        Opcode dyn_op = ma->is_non_blocking ? Opcode::NBA_NET_DYN_SLICE : Opcode::STORE_NET_DYN_SLICE;
        uint32_t packed_arg1 = (sw & 0xFFFFU) | ((dyn_flags & 0xFFFFU) << 16);
        ctx.instructions.emplace_back(dyn_op, static_cast<uint32_t>(nid), packed_arg1, dyn_imm);
        return true;
    }

    if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        if (nba->lhs_targets.size() > 1 || !nba->lhs_target_exprs.empty()) return false;
        if (nba->bit_idx2 || nba->bit_lsb2 || !nba->extra_indices.empty()) return false;
        if (nba->stream_lhs || nba->intra_delay > 0 || nba->has_intra_event) return false;
        const std::string& lhs_name = nba->lhs_targets.empty() ? nba->target : nba->lhs_targets[0];
        return compile_net_assign(true, lhs_name, nba->is_bound, nba->cached_net_id,
                                nba->rhs.get(), nba->bit_idx.get(), nba->bit_lsb.get(),
                                nba->is_plus_colon, nba->is_minus_colon);
    }

    if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
        uint32_t cond_w = 0;
        bool cond_s = false;
        if (!compile_node(if_s->condition.get(), ctx, cond_w, cond_s)) return false;

        size_t j_false = ctx.instructions.size();
        ctx.instructions.emplace_back(Opcode::JUMP_IF_ZERO, 0);

        if (!compile_statements(if_s->then_branch, ctx)) return false;

        if (!if_s->else_branch.empty()) {
            size_t j_end = ctx.instructions.size();
            ctx.instructions.emplace_back(Opcode::JUMP, 0);

            ctx.instructions[j_false].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j_false);

            if (!compile_statements(if_s->else_branch, ctx)) return false;

            ctx.instructions[j_end].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j_end);
        } else {
            ctx.instructions[j_false].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j_false);
        }
        return true;
    }

    if (auto cs = dynamic_cast<CaseStatementNode*>(stmt)) {
        if ((cs->case_type != CaseType::CASE && cs->case_type != CaseType::CASEZ && cs->case_type != CaseType::CASEX) || !cs->selector) return false;
        Opcode cmp_op = (cs->case_type == CaseType::CASEZ) ? Opcode::CASEZ_EQ :
                        (cs->case_type == CaseType::CASEX) ? Opcode::CASEX_EQ : Opcode::CASE_EQ;

        std::vector<size_t> exit_jumps;
        const CaseItem* default_item = nullptr;

        for (const auto& item : cs->items) {
            if (item.is_default) {
                default_item = &item;
                continue;
            }

            std::vector<ExpressionNode*> match_list;
            if (!item.match_exprs.empty()) {
                for (const auto& me : item.match_exprs) {
                    if (me) match_list.push_back(me.get());
                }
            } else if (item.match_expr) {
                match_list.push_back(item.match_expr.get());
            }

            if (match_list.empty()) return false;

            for (size_t i = 0; i < match_list.size(); ++i) {
                uint32_t sw = 0; bool ss = false;
                if (!compile_node(cs->selector.get(), ctx, sw, ss)) return false;
                uint32_t mw = 0; bool ms = false;
                if (!compile_node(match_list[i], ctx, mw, ms, sw)) return false;
                ctx.instructions.emplace_back(cmp_op);
                if (i > 0) {
                    ctx.instructions.emplace_back(Opcode::LOGIC_OR);
                }
            }

            size_t j_next = ctx.instructions.size();
            ctx.instructions.emplace_back(Opcode::JUMP_IF_ZERO, 0);

            if (!compile_statements(item.statements, ctx)) return false;

            size_t j_exit = ctx.instructions.size();
            ctx.instructions.emplace_back(Opcode::JUMP, 0);
            exit_jumps.push_back(j_exit);

            ctx.instructions[j_next].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j_next);
        }

        if (default_item) {
            if (!compile_statements(default_item->statements, ctx)) return false;
        }

        for (size_t j : exit_jumps) {
            ctx.instructions[j].arg0 = static_cast<uint32_t>(ctx.instructions.size() - j);
        }
        return true;
    }

    return false;
}

bool BytecodeCompiler::compile_process(BoundProcess& bp, Engine& engine) {
    if (!bp.proc || bp.proc->body.empty()) return false;

    CompileContext ctx{engine, bp.scope, {}, true};
    if (!compile_statements(bp.proc->body, ctx)) {
        return false;
    }

    if (ctx.instructions.empty()) return false;

    ctx.instructions.emplace_back(Opcode::DONE);

    bp.compiled_body.instructions = std::move(ctx.instructions);
    bp.compiled_body.mem_table = std::move(ctx.mem_table);
    bp.compiled_body.num_locals = ctx.num_locals;
    bp.compiled_body.is_compiled = true;
    bp.compiled_body.is_pure_2state_64 = ctx.is_pure_2state_64;
    bp.comb_target_nets.clear();
    for (const auto& inst : bp.compiled_body.instructions) {
        if (inst.op == Opcode::STORE_NET_U64 || inst.op == Opcode::STORE_NET_VAL ||
            inst.op == Opcode::STORE_NET_SLICE || inst.op == Opcode::STORE_NET_DYN_SLICE) {
            if (std::find(bp.comb_target_nets.begin(), bp.comb_target_nets.end(), inst.arg0) == bp.comb_target_nets.end()) {
                bp.comb_target_nets.push_back(inst.arg0);
            }
        }
    }
    return true;
}
