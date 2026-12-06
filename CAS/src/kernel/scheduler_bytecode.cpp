#include "scheduler_internal.hpp"
#include "../../include/kernel/elaborator.hpp"

struct U64StackItem {
    uint64_t val;
    uint32_t width;
};

static inline int64_t sign_extend_u64_idx(uint64_t val, uint32_t width, bool is_signed) {
    if (!is_signed || width == 0 || width >= 64) return static_cast<int64_t>(val);
    uint64_t mask = (1ULL << width) - 1ULL;
    uint64_t v = val & mask;
    if ((v >> (width - 1)) & 1ULL) {
        v |= (~0ULL << width);
    }
    return static_cast<int64_t>(v);
}

static inline bool compute_dyn_slice_lsb(int64_t idx, uint32_t sw, uint32_t flags, uint64_t imm64, int64_t& out_lsb) {
    int32_t base_right = static_cast<int32_t>(static_cast<uint32_t>(imm64 & 0xFFFFFFFFULL));
    uint32_t elem_w = static_cast<uint32_t>(imm64 >> 32);
    if (elem_w == 0) elem_w = 1;
    if (flags & 2U) {
        // Indexed part-select (+: or -:)
        int64_t lsb = (flags & 1U) ? (idx - (static_cast<int64_t>(sw) - 1) - base_right) : (idx - base_right);
        if (lsb < 0) return false;
        out_lsb = lsb;
        return true;
    }
    int64_t rel = (flags & 4U) ? (static_cast<int64_t>(base_right) - idx) : (idx - static_cast<int64_t>(base_right));
    if (rel < 0) return false;
    out_lsb = rel * static_cast<int64_t>(elem_w);
    return true;
}

bool StratifiedScheduler::execute_bytecode_2state_64(const CompiledExpr& expr, uint64_t& out_val) {
    U64StackItem stack[64];
    int sp = 0;
    U64StackItem locals[32] = {};
    const auto& insts = expr.instructions;
    size_t pc = 0;
    uint32_t loop_guard = 0;

    while (pc < insts.size()) {
        const auto& inst = insts[pc];
        switch (inst.op) {
            case Opcode::PUSH_NET_VAL:
            case Opcode::PUSH_NET_U64: {
                if (inst.arg0 >= engine.netlist.size()) return false;
                const auto& net = engine.netlist[inst.arg0];
                if (__builtin_expect(net.value.bval != 0, 0)) return false;
                stack[sp++] = {net.value.aval, net.width};
                break;
            }
            case Opcode::PUSH_CONST_VAL:
            case Opcode::PUSH_CONST_U64: {
                stack[sp++] = {inst.imm64, inst.arg0};
                break;
            }
            case Opcode::LOAD_MEM_WORD: {
                if (sp < 1 || inst.arg0 >= expr.mem_table.size()) return false;
                auto addr_it = stack[--sp];
                MemoryArray* mptr = expr.mem_table[inst.arg0].ptr;
                if (!mptr || mptr->word_width > 64) return false;
                int64_t idx = sign_extend_u64_idx(addr_it.val, addr_it.width, inst.arg1 != 0);
                if (!mptr->is_valid_index(idx)) return false;
                size_t off = mptr->to_word_offset(idx);
                if (off >= mptr->words.size()) return false;
                const auto& wv = mptr->words[off];
                if (__builtin_expect(wv.bval != 0, 0)) return false;
                stack[sp++] = {wv.aval, mptr->word_width};
                break;
            }
            case Opcode::ADD: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
                stack[sp++] = {a.val + b.val, w};
                break;
            }
            case Opcode::SUB: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
                stack[sp++] = {a.val - b.val, w};
                break;
            }
            case Opcode::MUL: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, a.width + b.width);
                stack[sp++] = {a.val * b.val, w};
                break;
            }
            case Opcode::DIV: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                if (b.val == 0) return false;
                stack[sp++] = {a.val / b.val, a.width};
                break;
            }
            case Opcode::MOD: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                if (b.val == 0) return false;
                stack[sp++] = {a.val % b.val, a.width};
                break;
            }
            case Opcode::AND: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val & b.val, w};
                break;
            }
            case Opcode::OR: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val | b.val, w};
                break;
            }
            case Opcode::XOR: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val ^ b.val, w};
                break;
            }
            case Opcode::XNOR: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                stack[sp++] = {(~(a.val ^ b.val)) & mask, w};
                break;
            }
            case Opcode::SHL: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint64_t res = (b.val >= a.width) ? 0ULL : (a.val << b.val);
                stack[sp++] = {res, a.width};
                break;
            }
            case Opcode::SHR: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint64_t res = (b.val >= a.width) ? 0ULL : (a.val >> b.val);
                stack[sp++] = {res, a.width};
                break;
            }
            case Opcode::SRA: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                if (!is_s) {
                    uint64_t res = (b.val >= a.width) ? 0ULL : (a.val >> b.val);
                    stack[sp++] = {res, a.width};
                } else {
                    if (a.width == 0) { stack[sp++] = {0, 0}; break; }
                    bool sign_bit = (a.val >> (a.width - 1)) & 1ULL;
                    if (b.val >= a.width) {
                        uint64_t res = sign_bit ? ((a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1)) : 0ULL;
                        stack[sp++] = {res, a.width};
                    } else {
                        uint64_t res = a.val >> b.val;
                        if (sign_bit) {
                            uint64_t fill_mask = (~0ULL) << (a.width - b.val);
                            uint64_t width_mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                            res |= (fill_mask & width_mask);
                        }
                        stack[sp++] = {res, a.width};
                    }
                }
                break;
            }
            case Opcode::EQ:
            case Opcode::CASE_EQ: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val == b.val) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::NE:
            case Opcode::CASE_NE: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != b.val) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::LT: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) < sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val < b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                break;
            }
            case Opcode::LE: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) <= sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val <= b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                break;
            }
            case Opcode::GT: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) > sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val > b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                break;
            }
            case Opcode::GE: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) >= sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val >= b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                break;
            }
            case Opcode::LOGIC_AND: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != 0 && b.val != 0) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::LOGIC_OR: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != 0 || b.val != 0) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::NOT: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                stack[sp++] = {(a.val == 0) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::BIT_NOT: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {(~a.val) & mask, a.width};
                break;
            }
            case Opcode::NEG: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {(~a.val + 1) & mask, a.width};
                break;
            }
            case Opcode::RED_AND: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) == mask) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::RED_NAND: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) == mask) ? 0ULL : 1ULL, 1};
                break;
            }
            case Opcode::RED_OR: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) != 0) ? 1ULL : 0ULL, 1};
                break;
            }
            case Opcode::RED_NOR: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) != 0) ? 0ULL : 1ULL, 1};
                break;
            }
            case Opcode::RED_XOR: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {static_cast<uint64_t>(__builtin_parityll(a.val & mask)), 1};
                break;
            }
            case Opcode::RED_XNOR: {
                if (sp < 1) return false;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {static_cast<uint64_t>(__builtin_parityll(a.val & mask) ^ 1), 1};
                break;
            }
            case Opcode::TERNARY_MUX: {
                if (sp < 3) return false;
                auto f_val = stack[--sp];
                auto t_val = stack[--sp];
                auto cond  = stack[--sp];
                uint32_t w = std::max(t_val.width, f_val.width);
                stack[sp++] = {(cond.val != 0) ? t_val.val : f_val.val, w};
                break;
            }
            case Opcode::EXTRACT_SLICE: {
                if (sp < 1) return false;
                auto v = stack[--sp];
                uint32_t slice_w = inst.arg0;
                uint32_t lsb = inst.arg1;
                uint64_t mask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                uint64_t res = (lsb >= 64) ? 0ULL : ((v.val >> lsb) & mask);
                stack[sp++] = {res, slice_w};
                break;
            }
            case Opcode::EXTRACT_DYN_SLICE: {
                if (sp < 2) return false;
                auto idx_it = stack[--sp];
                auto v = stack[--sp];
                uint32_t slice_w = inst.arg0;
                int64_t idx = sign_extend_u64_idx(idx_it.val, idx_it.width, (inst.arg1 & 8U) != 0);
                int64_t lsb = 0;
                if (!compute_dyn_slice_lsb(idx, slice_w, inst.arg1, inst.imm64, lsb)) {
                    return false;
                }
                uint64_t mask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                uint64_t res = (lsb >= 64 || static_cast<uint64_t>(lsb) >= v.width) ? 0ULL : ((v.val >> lsb) & mask);
                stack[sp++] = {res, slice_w};
                break;
            }
            case Opcode::CONCAT: {
                uint32_t count = inst.arg0;
                if ((uint32_t)sp < count) return false;
                uint32_t total_w = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    total_w += stack[sp - count + i].width;
                }
                if (total_w > 64) return false;
                uint64_t new_a = 0;
                int shift = (int)total_w;
                for (uint32_t i = 0; i < count; ++i) {
                    const auto& elem = stack[sp - count + i];
                    shift -= elem.width;
                    uint64_t mask = (elem.width >= 64) ? ~0ULL : ((1ULL << elem.width) - 1);
                    if (shift >= 0) {
                        new_a |= ((elem.val & mask) << shift);
                    }
                }
                sp -= count;
                stack[sp++] = {new_a, total_w};
                break;
            }
            case Opcode::REPLICATE: {
                if (sp < 1) return false;
                auto v = stack[--sp];
                uint32_t rep_cnt = inst.arg0;
                uint32_t total_w = v.width * rep_cnt;
                if (total_w > 64 || v.width == 0) return false;
                uint64_t m = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                uint64_t unit = v.val & m;
                uint64_t res = 0;
                for (uint32_t i = 0; i < rep_cnt; ++i) {
                    res = (res << v.width) | unit;
                }
                stack[sp++] = {res, total_w};
                break;
            }
            case Opcode::CAST: {
                if (sp < 1) return false;
                auto v = stack[--sp];
                uint32_t tw = inst.arg0;
                if (tw > 64 || tw == 0) return false;
                uint64_t mask = (tw >= 64) ? ~0ULL : ((1ULL << tw) - 1);
                uint64_t res = v.val & mask;
                if (inst.arg1 != 0 && v.width < tw && v.width > 0) {
                    if ((v.val >> (v.width - 1)) & 1ULL) {
                        res = (v.val | ((~0ULL) << v.width)) & mask;
                    }
                }
                stack[sp++] = {res, tw};
                break;
            }
            case Opcode::CASEZ_EQ:
            case Opcode::CASEX_EQ: {
                if (sp < 2) return false;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                stack[sp++] = {(uint64_t)((a.val & mask) == (b.val & mask)), 1};
                break;
            }
            case Opcode::LOAD_LOCAL: {
                if (inst.arg0 >= 32 || sp >= 64) return false;
                stack[sp++] = locals[inst.arg0];
                break;
            }
            case Opcode::STORE_LOCAL: {
                if (inst.arg0 >= 32 || sp < 1) return false;
                auto v = stack[--sp];
                uint32_t lw = inst.arg1 ? inst.arg1 : v.width;
                uint64_t m = (lw >= 64) ? ~0ULL : ((1ULL << lw) - 1ULL);
                if (inst.imm64 != 0 && v.width > 0 && v.width < lw && v.width < 64 && ((v.val >> (v.width - 1)) & 1ULL)) {
                    v.val |= (~0ULL << v.width);
                }
                locals[inst.arg0] = {v.val & m, lw};
                break;
            }
            case Opcode::JUMP: {
                int32_t off = static_cast<int32_t>(inst.arg0);
                if (off <= 0 && ++loop_guard > 100000U) return false;
                pc = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                continue;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (sp < 1) return false;
                auto c = stack[--sp];
                if (c.val == 0ULL) {
                    int32_t off = static_cast<int32_t>(inst.arg0);
                    if (off <= 0 && ++loop_guard > 100000U) return false;
                    pc = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                    continue;
                }
                break;
            }
            case Opcode::DONE: {
                if (sp < 1) return false;
                out_val = stack[--sp].val;
                return true;
            }
        }
        pc++;
    }
    if (sp >= 1) {
        out_val = stack[--sp].val;
        return true;
    }
    return false;
}

LogicVal StratifiedScheduler::execute_bytecode_logicval(const CompiledExpr& expr) {
    LogicVal stack[64];
    int sp = 0;
    LogicVal locals[32];
    const auto& insts = expr.instructions;
    size_t pc = 0;
    uint32_t loop_guard = 0;

    while (pc < insts.size()) {
        const auto& inst = insts[pc];
        switch (inst.op) {
            case Opcode::PUSH_NET_VAL:
            case Opcode::PUSH_NET_U64: {
                if (inst.arg0 < engine.netlist.size()) {
                    stack[sp++] = engine.netlist[inst.arg0].value;
                    stack[sp - 1].is_signed = engine.netlist[inst.arg0].is_signed;
                } else {
                    stack[sp++] = LogicVal::make_x(inst.arg1 > 0 ? inst.arg1 : 1);
                }
                break;
            }
            case Opcode::PUSH_CONST_VAL:
            case Opcode::PUSH_CONST_U64: {
                stack[sp++] = inst.imm_val;
                break;
            }
            case Opcode::ADD: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ext_a = (a.width != w) ? LogicOps::cast_width(a, w, expr_signed) : a;
                LogicVal ext_b = (b.width != w) ? LogicOps::cast_width(b, w, expr_signed) : b;
                if (ext_a.is_unknown() || ext_b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, ext_a.aval + ext_b.aval, expr_signed);
                }
                break;
            }
            case Opcode::SUB: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ext_a = (a.width != w) ? LogicOps::cast_width(a, w, expr_signed) : a;
                LogicVal ext_b = (b.width != w) ? LogicOps::cast_width(b, w, expr_signed) : b;
                if (ext_a.is_unknown() || ext_b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, ext_a.aval - ext_b.aval, expr_signed);
                }
                break;
            }
            case Opcode::MUL: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::min(64U, a.width + b.width);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, a.aval * b.aval, expr_signed);
                }
                break;
            }
            case Opcode::DIV: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown() || b.aval == 0) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    stack[sp++] = LogicVal::make_known(a.width, a.aval / b.aval, inst.arg1 != 0);
                }
                break;
            }
            case Opcode::MOD: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown() || b.aval == 0) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    stack[sp++] = LogicVal::make_known(a.width, a.aval % b.aval, inst.arg1 != 0);
                }
                break;
            }
            case Opcode::AND: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_and(a, b);
                break;
            }
            case Opcode::OR: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_or(a, b);
                break;
            }
            case Opcode::XOR: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_xor(a, b);
                break;
            }
            case Opcode::XNOR: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_not(LogicOps::bitwise_xor(a, b));
                break;
            }
            case Opcode::SHL: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::shift_left(a, b);
                break;
            }
            case Opcode::SHR: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::shift_right(a, b);
                break;
            }
            case Opcode::SRA: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::arith_shift_right(a, b, inst.arg1 != 0);
                break;
            }
            case Opcode::EQ: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ea = (a.width != w) ? LogicOps::cast_width(a, w, false) : a;
                LogicVal eb = (b.width != w) ? LogicOps::cast_width(b, w, false) : b;
                stack[sp++] = LogicOps::logical_eq(ea, eb);
                break;
            }
            case Opcode::NE: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ea = (a.width != w) ? LogicOps::cast_width(a, w, false) : a;
                LogicVal eb = (b.width != w) ? LogicOps::cast_width(b, w, false) : b;
                stack[sp++] = LogicOps::logical_neq(ea, eb);
                break;
            }
            case Opcode::CASE_EQ: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::case_eq(a, b);
                break;
            }
            case Opcode::CASE_NE: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::case_neq(a, b);
                break;
            }
            case Opcode::LT: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() < b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval < b.aval) ? 1 : 0);
                }
                break;
            }
            case Opcode::LE: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() <= b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval <= b.aval) ? 1 : 0);
                }
                break;
            }
            case Opcode::GT: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() > b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval > b.aval) ? 1 : 0);
                }
                break;
            }
            case Opcode::GE: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() >= b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval >= b.aval) ? 1 : 0);
                }
                break;
            }
            case Opcode::LOGIC_AND: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (!a.is_unknown() && a.aval == 0) {
                    stack[sp++] = LogicVal::make_known(1, 0);
                } else if (!b.is_unknown() && b.aval == 0) {
                    stack[sp++] = LogicVal::make_known(1, 0);
                } else if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, 1);
                }
                break;
            }
            case Opcode::LOGIC_OR: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (!a.is_unknown() && a.aval != 0) {
                    stack[sp++] = LogicVal::make_known(1, 1);
                } else if (!b.is_unknown() && b.aval != 0) {
                    stack[sp++] = LogicVal::make_known(1, 1);
                } else if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, 0);
                }
                break;
            }
            case Opcode::NOT: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval == 0) ? 1 : 0);
                }
                break;
            }
            case Opcode::BIT_NOT: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_not(a);
                break;
            }
            case Opcode::NEG: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                    uint64_t neg_a = (~a.aval + 1) & mask;
                    stack[sp++] = LogicVal(a.width, neg_a, 0, true);
                }
                break;
            }
            case Opcode::RED_AND: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_and(stack[sp - 1]);
                break;
            }
            case Opcode::RED_NAND: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_nand(stack[sp - 1]);
                break;
            }
            case Opcode::RED_OR: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_or(stack[sp - 1]);
                break;
            }
            case Opcode::RED_NOR: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_nor(stack[sp - 1]);
                break;
            }
            case Opcode::RED_XOR: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_xor(stack[sp - 1]);
                break;
            }
            case Opcode::RED_XNOR: {
                if (sp < 1) return LogicVal::make_x(1);
                stack[sp - 1] = LogicOps::reduce_xnor(stack[sp - 1]);
                break;
            }
            case Opcode::TERNARY_MUX: {
                if (sp < 3) return LogicVal::make_x(1);
                LogicVal f_val = std::move(stack[--sp]);
                LogicVal t_val = std::move(stack[--sp]);
                LogicVal cond  = std::move(stack[--sp]);
                stack[sp++] = LogicOps::ternary(cond, t_val, f_val);
                break;
            }
            case Opcode::EXTRACT_SLICE: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal v = std::move(stack[--sp]);
                uint32_t slice_w = inst.arg0;
                uint32_t lsb = inst.arg1;
                stack[sp++] = v.extract_slice(lsb, slice_w);
                break;
            }
            case Opcode::LOAD_MEM_WORD: {
                if (sp < 1 || inst.arg0 >= expr.mem_table.size()) return LogicVal::make_x(1);
                LogicVal addr_v = std::move(stack[--sp]);
                MemoryArray* mptr = expr.mem_table[inst.arg0].ptr;
                if (!mptr) return LogicVal::make_x(1);
                if (addr_v.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(mptr->word_width);
                } else {
                    int64_t idx = sign_extend_u64_idx(addr_v.aval, addr_v.width, inst.arg1 != 0);
                    stack[sp++] = mptr->get_word(idx);
                }
                break;
            }
            case Opcode::EXTRACT_DYN_SLICE: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal idx_v = std::move(stack[--sp]);
                LogicVal v = std::move(stack[--sp]);
                uint32_t slice_w = inst.arg0;
                if (idx_v.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(slice_w);
                } else {
                    int64_t idx = sign_extend_u64_idx(idx_v.aval, idx_v.width, (inst.arg1 & 8U) != 0);
                    int64_t lsb = 0;
                    if (!compute_dyn_slice_lsb(idx, slice_w, inst.arg1, inst.imm64, lsb) || static_cast<uint64_t>(lsb) >= v.width) {
                        stack[sp++] = LogicVal::make_x(slice_w);
                    } else {
                        stack[sp++] = v.extract_slice(static_cast<uint32_t>(lsb), slice_w);
                    }
                }
                break;
            }
            case Opcode::CONCAT: {
                uint32_t count = inst.arg0;
                if ((uint32_t)sp < count) return LogicVal::make_x(1);
                uint32_t total_w = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    total_w += stack[sp - count + i].width;
                }
                if (total_w <= 64) {
                    uint64_t new_a = 0;
                    uint64_t new_b = 0;
                    int shift = (int)total_w;
                    for (uint32_t i = 0; i < count; ++i) {
                        const auto& v = stack[sp - count + i];
                        shift -= v.width;
                        uint64_t mask = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                        if (shift >= 0) {
                            new_a |= ((v.aval & mask) << shift);
                            new_b |= ((v.bval & mask) << shift);
                        }
                    }
                    sp -= count;
                    stack[sp++] = LogicVal(total_w, new_a, new_b);
                } else {
                    LogicVal res(total_w, 0, 0);
                    uint32_t cur_offset = 0;
                    for (int i = (int)count - 1; i >= 0; --i) {
                        const auto& v = stack[sp - count + i];
                        res.deposit_slice(cur_offset, v.width, v);
                        cur_offset += v.width;
                    }
                    sp -= count;
                    stack[sp++] = std::move(res);
                }
                break;
            }
            case Opcode::REPLICATE: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal v = std::move(stack[--sp]);
                uint32_t rep_cnt = inst.arg0;
                uint32_t total_w = v.width * rep_cnt;
                if (total_w == 0) {
                    stack[sp++] = LogicVal(1, 0, 0);
                } else if (total_w <= 64 && v.width <= 64) {
                    uint64_t m = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                    uint64_t ua = v.aval & m;
                    uint64_t ub = v.bval & m;
                    uint64_t ra = 0, rb = 0;
                    for (uint32_t i = 0; i < rep_cnt; ++i) {
                        ra = (ra << v.width) | ua;
                        rb = (rb << v.width) | ub;
                    }
                    stack[sp++] = LogicVal(total_w, ra, rb);
                } else {
                    LogicVal res(total_w, 0, 0);
                    for (uint32_t i = 0; i < rep_cnt; ++i) {
                        res.deposit_slice(i * v.width, v.width, v);
                    }
                    stack[sp++] = std::move(res);
                }
                break;
            }
            case Opcode::CAST: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal v = std::move(stack[--sp]);
                uint32_t tw = inst.arg0 > 0 ? inst.arg0 : v.width;
                bool is_sgn = (inst.arg1 != 0);
                LogicVal res = (v.width != tw) ? LogicOps::cast_width(v, tw, is_sgn) : v;
                res.is_signed = is_sgn;
                stack[sp++] = std::move(res);
                break;
            }
            case Opcode::CASEZ_EQ: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::casez_eq(a, b);
                break;
            }
            case Opcode::CASEX_EQ: {
                if (sp < 2) return LogicVal::make_x(1);
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::casex_eq(a, b);
                break;
            }
            case Opcode::LOAD_LOCAL: {
                if (inst.arg0 >= 32 || sp >= 64) return LogicVal::make_x(1);
                stack[sp++] = locals[inst.arg0];
                break;
            }
            case Opcode::STORE_LOCAL: {
                if (inst.arg0 >= 32 || sp < 1) return LogicVal::make_x(1);
                LogicVal v = std::move(stack[--sp]);
                uint32_t lw = inst.arg1 ? inst.arg1 : v.width;
                bool ls = (inst.imm64 != 0);
                LogicVal dst_v = v;
                dst_v.width = lw;
                dst_v.is_signed = ls;
                dst_v.mask();
                locals[inst.arg0] = std::move(dst_v);
                break;
            }
            case Opcode::JUMP: {
                int32_t off = static_cast<int32_t>(inst.arg0);
                if (off <= 0 && ++loop_guard > 100000U) return LogicVal::make_x(1);
                pc = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                continue;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal c = std::move(stack[--sp]);
                if (!c.to_bool()) {
                    int32_t off = static_cast<int32_t>(inst.arg0);
                    if (off <= 0 && ++loop_guard > 100000U) return LogicVal::make_x(1);
                    pc = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                    continue;
                }
                break;
            }
            case Opcode::DONE: {
                if (sp < 1) return LogicVal::make_x(1);
                LogicVal res = stack[--sp];
                if (expr.result_signed) {
                    res.is_signed = true;
                }
                return res;
            }
        }
        pc++;
    }
    if (sp >= 1) {
        LogicVal res = stack[--sp];
        if (expr.result_signed) {
            res.is_signed = true;
        }
        return res;
    }
    return LogicVal::make_x(1);
}

bool StratifiedScheduler::execute_process_bytecode_2state_64(BoundProcess& bp) {
    const auto& instructions = bp.compiled_body.instructions;
    U64StackItem stack[64];
    int sp = 0;

    struct UndoEntry {
        uint32_t net_id;
        LogicVal old_value;
    };
    UndoEntry undo_log[32];
    int num_undos = 0;

    struct StagedNBA {
        uint32_t net_id;
        uint64_t val;
        uint32_t width;
        uint32_t offset;
        uint32_t slice_width;
        bool is_slice;
        bool is_signed;
    };
    StagedNBA staged_nbas[64];
    int num_staged_nbas = 0;

    struct StagedMemNBA {
        uint32_t mem_idx;
        int64_t word_off;
        uint64_t val;
        uint32_t width;
        uint32_t offset;
        uint32_t slice_width;
        bool is_slice;
    };
    StagedMemNBA staged_mem_nbas[64];
    int num_staged_mem_nbas = 0;

    U64StackItem locals[32] = {};
    uint64_t loop_guard = 0;

    size_t pc = 0;
    while (pc < instructions.size()) {
        const auto& inst = instructions[pc];
        switch (inst.op) {
            case Opcode::PUSH_NET_VAL:
            case Opcode::PUSH_NET_U64: {
                if (inst.arg0 >= engine.netlist.size() || sp >= 64) goto fail;
                const auto& net = engine.netlist[inst.arg0];
                if (__builtin_expect(net.value.bval != 0, 0)) goto fail;
                stack[sp++] = {net.value.aval, net.width};
                pc++;
                break;
            }
            case Opcode::PUSH_CONST_VAL:
            case Opcode::PUSH_CONST_U64: {
                if (sp >= 64) goto fail;
                stack[sp++] = {inst.imm64, inst.arg0};
                pc++;
                break;
            }
            case Opcode::LOAD_LOCAL: {
                if (inst.arg0 >= 32 || sp >= 64) goto fail;
                stack[sp++] = locals[inst.arg0];
                pc++;
                break;
            }
            case Opcode::STORE_LOCAL: {
                if (sp < 1 || inst.arg0 >= 32) goto fail;
                auto v = stack[--sp];
                uint32_t lw = inst.arg1;
                uint64_t mask = (lw >= 64) ? ~0ULL : ((1ULL << lw) - 1);
                locals[inst.arg0] = {v.val & mask, lw};
                pc++;
                break;
            }
            case Opcode::LOAD_MEM_WORD: {
                if (sp < 1 || inst.arg0 >= bp.compiled_body.mem_table.size()) goto fail;
                auto addr_it = stack[--sp];
                MemoryArray* mptr = bp.compiled_body.mem_table[inst.arg0].ptr;
                if (!mptr || mptr->word_width > 64) goto fail;
                int64_t idx = sign_extend_u64_idx(addr_it.val, addr_it.width, inst.arg1 != 0);
                if (!mptr->is_valid_index(idx)) goto fail;
                size_t off = mptr->to_word_offset(idx);
                if (off >= mptr->words.size()) goto fail;
                const auto& wv = mptr->words[off];
                if (__builtin_expect(wv.bval != 0, 0)) goto fail;
                stack[sp++] = {wv.aval, mptr->word_width};
                pc++;
                break;
            }
            case Opcode::ADD: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
                stack[sp++] = {a.val + b.val, w};
                pc++;
                break;
            }
            case Opcode::SUB: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
                stack[sp++] = {a.val - b.val, w};
                pc++;
                break;
            }
            case Opcode::MUL: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::min(64U, a.width + b.width);
                stack[sp++] = {a.val * b.val, w};
                pc++;
                break;
            }
            case Opcode::DIV: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                if (b.val == 0) goto fail;
                stack[sp++] = {a.val / b.val, a.width};
                pc++;
                break;
            }
            case Opcode::MOD: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                if (b.val == 0) goto fail;
                stack[sp++] = {a.val % b.val, a.width};
                pc++;
                break;
            }
            case Opcode::AND: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val & b.val, w};
                pc++;
                break;
            }
            case Opcode::OR: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val | b.val, w};
                pc++;
                break;
            }
            case Opcode::XOR: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                stack[sp++] = {a.val ^ b.val, w};
                pc++;
                break;
            }
            case Opcode::XNOR: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                stack[sp++] = {(~(a.val ^ b.val)) & mask, w};
                pc++;
                break;
            }
            case Opcode::SHL: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint64_t res = (b.val >= a.width) ? 0ULL : (a.val << b.val);
                stack[sp++] = {res, a.width};
                pc++;
                break;
            }
            case Opcode::SHR: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint64_t res = (b.val >= a.width) ? 0ULL : (a.val >> b.val);
                stack[sp++] = {res, a.width};
                pc++;
                break;
            }
            case Opcode::SRA: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                if (!is_s) {
                    uint64_t res = (b.val >= a.width) ? 0ULL : (a.val >> b.val);
                    stack[sp++] = {res, a.width};
                } else {
                    if (a.width == 0) { stack[sp++] = {0, 0}; pc++; break; }
                    bool sign_bit = (a.val >> (a.width - 1)) & 1ULL;
                    if (b.val >= a.width) {
                        uint64_t res = sign_bit ? ((a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1)) : 0ULL;
                        stack[sp++] = {res, a.width};
                    } else {
                        uint64_t res = a.val >> b.val;
                        if (sign_bit) {
                            uint64_t fill_mask = (~0ULL) << (a.width - b.val);
                            uint64_t width_mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                            res |= (fill_mask & width_mask);
                        }
                        stack[sp++] = {res, a.width};
                    }
                }
                pc++;
                break;
            }
            case Opcode::EQ:
            case Opcode::CASE_EQ: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val == b.val) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::NE:
            case Opcode::CASE_NE: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != b.val) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::LT: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) < sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val < b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                pc++;
                break;
            }
            case Opcode::LE: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) <= sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val <= b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                pc++;
                break;
            }
            case Opcode::GT: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) > sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val > b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                pc++;
                break;
            }
            case Opcode::GE: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                bool is_s = (inst.arg1 != 0);
                uint64_t res = is_s ? (sign_extend_u64_idx(a.val, a.width, true) >= sign_extend_u64_idx(b.val, b.width, true) ? 1ULL : 0ULL)
                                    : (a.val >= b.val ? 1ULL : 0ULL);
                stack[sp++] = {res, 1};
                pc++;
                break;
            }
            case Opcode::LOGIC_AND: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != 0 && b.val != 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::LOGIC_OR: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                stack[sp++] = {(a.val != 0 || b.val != 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::NOT: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                stack[sp++] = {(a.val == 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::BIT_NOT: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {(~a.val) & mask, a.width};
                pc++;
                break;
            }
            case Opcode::NEG: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((~a.val + 1)) & mask, a.width};
                pc++;
                break;
            }
            case Opcode::RED_AND: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) == mask && a.width > 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::RED_NAND: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) == mask && a.width > 0) ? 0ULL : 1ULL, 1};
                pc++;
                break;
            }
            case Opcode::RED_OR: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) != 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::RED_NOR: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                stack[sp++] = {((a.val & mask) == 0) ? 1ULL : 0ULL, 1};
                pc++;
                break;
            }
            case Opcode::RED_XOR: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                uint64_t v = a.val & mask;
                stack[sp++] = {static_cast<uint64_t>(__builtin_parityll(v)), 1};
                pc++;
                break;
            }
            case Opcode::RED_XNOR: {
                if (sp < 1) goto fail;
                auto a = stack[--sp];
                uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                uint64_t v = a.val & mask;
                stack[sp++] = {static_cast<uint64_t>(__builtin_parityll(v) ^ 1), 1};
                pc++;
                break;
            }
            case Opcode::TERNARY_MUX: {
                if (sp < 3) goto fail;
                auto f = stack[--sp];
                auto t = stack[--sp];
                auto c = stack[--sp];
                stack[sp++] = (c.val != 0) ? t : f;
                pc++;
                break;
            }
            case Opcode::CONCAT: {
                uint32_t count = inst.arg0;
                uint32_t tot_w = inst.arg1;
                if ((uint32_t)sp < count || tot_w > 64) goto fail;
                uint64_t res = 0;
                int start_idx = sp - (int)count;
                for (int i = 0; i < (int)count; ++i) {
                    const auto& elem = stack[start_idx + i];
                    uint64_t m = (elem.width >= 64) ? ~0ULL : ((1ULL << elem.width) - 1);
                    res = (res << elem.width) | (elem.val & m);
                }
                sp = start_idx;
                stack[sp++] = {res, tot_w};
                pc++;
                break;
            }
            case Opcode::EXTRACT_SLICE: {
                if (sp < 1) goto fail;
                auto v = stack[--sp];
                uint32_t slice_w = inst.arg0;
                uint32_t lsb = inst.arg1;
                uint64_t mask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                uint64_t res = (lsb >= 64) ? 0ULL : ((v.val >> lsb) & mask);
                stack[sp++] = {res, slice_w};
                pc++;
                break;
            }
            case Opcode::EXTRACT_DYN_SLICE: {
                if (sp < 2) goto fail;
                auto idx_it = stack[--sp];
                auto v = stack[--sp];
                uint32_t slice_w = inst.arg0;
                int64_t idx = sign_extend_u64_idx(idx_it.val, idx_it.width, (inst.arg1 & 8U) != 0);
                int64_t lsb = 0;
                if (!compute_dyn_slice_lsb(idx, slice_w, inst.arg1, inst.imm64, lsb)) {
                    goto fail;
                }
                uint64_t mask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                uint64_t res = (lsb >= 64 || static_cast<uint64_t>(lsb) >= v.width) ? 0ULL : ((v.val >> lsb) & mask);
                stack[sp++] = {res, slice_w};
                pc++;
                break;
            }
            case Opcode::REPLICATE: {
                if (sp < 1) goto fail;
                auto v = stack[--sp];
                uint32_t rep_cnt = inst.arg0;
                uint32_t total_w = v.width * rep_cnt;
                if (total_w > 64 || v.width == 0) goto fail;
                uint64_t m = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                uint64_t unit = v.val & m;
                uint64_t res = 0;
                for (uint32_t i = 0; i < rep_cnt; ++i) {
                    res = (res << v.width) | unit;
                }
                stack[sp++] = {res, total_w};
                pc++;
                break;
            }
            case Opcode::CAST: {
                if (sp < 1) goto fail;
                auto v = stack[--sp];
                uint32_t tw = inst.arg0;
                if (tw > 64 || tw == 0) goto fail;
                uint64_t mask = (tw >= 64) ? ~0ULL : ((1ULL << tw) - 1);
                uint64_t res = v.val & mask;
                if (inst.arg1 != 0 && v.width < tw && v.width > 0) {
                    if ((v.val >> (v.width - 1)) & 1ULL) {
                        res = (v.val | ((~0ULL) << v.width)) & mask;
                    }
                }
                stack[sp++] = {res, tw};
                pc++;
                break;
            }
            case Opcode::CASEZ_EQ:
            case Opcode::CASEX_EQ: {
                if (sp < 2) goto fail;
                auto b = stack[--sp];
                auto a = stack[--sp];
                uint32_t w = std::max(a.width, b.width);
                uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                stack[sp++] = {(uint64_t)((a.val & mask) == (b.val & mask)), 1};
                pc++;
                break;
            }
            case Opcode::STORE_NET_SLICE: {
                if (sp < 1) goto fail;
                auto val_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (target_id >= engine.netlist.size()) goto fail;
                auto& target_net = engine.netlist[target_id];
                if (target_net.width > 64 || target_net.value.bval != 0) goto fail;
                if (!target_net.has_procedural_assign && lsb < target_net.width) {
                    uint32_t eff_w = std::min(slice_w, target_net.width - lsb);
                    uint64_t smask = (eff_w >= 64) ? ~0ULL : ((1ULL << eff_w) - 1);
                    bool already_recorded = false;
                    for (int i = 0; i < num_undos; ++i) {
                        if (undo_log[i].net_id == target_id) { already_recorded = true; break; }
                    }
                    if (!already_recorded) {
                        if (num_undos >= 32) goto fail;
                        undo_log[num_undos++] = {target_id, target_net.value};
                    }
                    uint64_t nmask = (target_net.width >= 64) ? ~0ULL : ((1ULL << target_net.width) - 1);
                    target_net.value.aval = ((target_net.value.aval & ~(smask << lsb)) | ((val_item.val & smask) << lsb)) & nmask;
                }
                pc++;
                break;
            }
            case Opcode::STORE_NET_U64: {
                if (sp < 1) goto fail;
                auto val_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                if (target_id >= engine.netlist.size()) goto fail;
                auto& target_net = engine.netlist[target_id];
                if (!target_net.has_procedural_assign) {
                    uint64_t mask = (target_net.width >= 64) ? ~0ULL : ((1ULL << target_net.width) - 1);
                    uint64_t new_aval = val_item.val & mask;
                    if (target_net.is_signed && val_item.width < target_net.width && val_item.width > 0) {
                        bool sign_bit = (val_item.val >> (val_item.width - 1)) & 1ULL;
                        if (sign_bit) {
                            uint64_t sign_ext = (~0ULL) << val_item.width;
                            new_aval = (val_item.val | sign_ext) & mask;
                        }
                    }
                    bool already_recorded = false;
                    for (int i = 0; i < num_undos; ++i) {
                        if (undo_log[i].net_id == target_id) {
                            already_recorded = true;
                            break;
                        }
                    }
                    if (!already_recorded) {
                        if (num_undos >= 32) goto fail;
                        undo_log[num_undos++] = {target_id, target_net.value};
                    }
                    target_net.value.aval = new_aval;
                    target_net.value.bval = 0;
                }
                pc++;
                break;
            }
            case Opcode::STORE_NET_VAL: {
                goto fail;
            }
            case Opcode::NBA_NET_SLICE: {
                if (sp < 1 || num_staged_nbas >= 64) goto fail;
                auto val_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (target_id >= engine.netlist.size()) goto fail;
                const auto& target_net = engine.netlist[target_id];
                if (target_net.width > 64) goto fail;
                uint64_t smask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                staged_nbas[num_staged_nbas++] = {target_id, val_item.val & smask, slice_w, lsb, slice_w, true, false};
                pc++;
                break;
            }
            case Opcode::NBA_NET_U64: {
                if (sp < 1 || num_staged_nbas >= 64) goto fail;
                auto val_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                if (target_id >= engine.netlist.size()) goto fail;
                const auto& target_net = engine.netlist[target_id];
                if (target_net.width > 64) goto fail;
                uint64_t mask = (target_net.width >= 64) ? ~0ULL : ((1ULL << target_net.width) - 1);
                uint64_t new_aval = val_item.val & mask;
                if (target_net.is_signed && val_item.width < target_net.width && val_item.width > 0) {
                    bool sign_bit = (val_item.val >> (val_item.width - 1)) & 1ULL;
                    if (sign_bit) {
                        uint64_t sign_ext = (~0ULL) << val_item.width;
                        new_aval = (val_item.val | sign_ext) & mask;
                    }
                }
                staged_nbas[num_staged_nbas++] = {target_id, new_aval, target_net.width, 0, 0, false, target_net.is_signed};
                pc++;
                break;
            }
            case Opcode::NBA_NET_VAL: {
                goto fail;
            }
            case Opcode::STORE_NET_DYN_SLICE: {
                if (sp < 2) goto fail;
                auto val_item = stack[--sp];
                auto idx_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                uint32_t flags = (inst.arg1 >> 16) & 0xFFFFU;
                if (target_id >= engine.netlist.size()) goto fail;
                auto& target_net = engine.netlist[target_id];
                if (target_net.width > 64 || target_net.value.bval != 0) goto fail;
                int64_t idx = sign_extend_u64_idx(idx_item.val, idx_item.width, (flags & 8U) != 0);
                int64_t lsb = 0;
                if (compute_dyn_slice_lsb(idx, slice_w, flags, inst.imm64, lsb) && !target_net.has_procedural_assign && lsb < target_net.width) {
                    uint32_t eff_w = std::min(slice_w, static_cast<uint32_t>(target_net.width - lsb));
                    uint64_t smask = (eff_w >= 64) ? ~0ULL : ((1ULL << eff_w) - 1);
                    bool already_recorded = false;
                    for (int i = 0; i < num_undos; ++i) {
                        if (undo_log[i].net_id == target_id) { already_recorded = true; break; }
                    }
                    if (!already_recorded) {
                        if (num_undos >= 32) goto fail;
                        undo_log[num_undos++] = {target_id, target_net.value};
                    }
                    uint64_t nmask = (target_net.width >= 64) ? ~0ULL : ((1ULL << target_net.width) - 1);
                    target_net.value.aval = ((target_net.value.aval & ~(smask << lsb)) | ((val_item.val & smask) << lsb)) & nmask;
                }
                pc++;
                break;
            }
            case Opcode::NBA_NET_DYN_SLICE: {
                if (sp < 2 || num_staged_nbas >= 64) goto fail;
                auto val_item = stack[--sp];
                auto idx_item = stack[--sp];
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                uint32_t flags = (inst.arg1 >> 16) & 0xFFFFU;
                if (target_id >= engine.netlist.size()) goto fail;
                const auto& target_net = engine.netlist[target_id];
                if (target_net.width > 64) goto fail;
                int64_t idx = sign_extend_u64_idx(idx_item.val, idx_item.width, (flags & 8U) != 0);
                int64_t lsb = 0;
                if (compute_dyn_slice_lsb(idx, slice_w, flags, inst.imm64, lsb) && lsb < target_net.width) {
                    uint64_t smask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                    staged_nbas[num_staged_nbas++] = {target_id, val_item.val & smask, slice_w, static_cast<uint32_t>(lsb), slice_w, true, false};
                }
                pc++;
                break;
            }
            case Opcode::NBA_MEM_WORD: {
                if (sp < 2 || num_staged_mem_nbas >= 64 || inst.arg0 >= bp.compiled_body.mem_table.size()) goto fail;
                auto val_item = stack[--sp];
                auto addr_item = stack[--sp];
                MemoryArray* mptr = bp.compiled_body.mem_table[inst.arg0].ptr;
                if (!mptr || mptr->word_width > 64) goto fail;
                int64_t idx = sign_extend_u64_idx(addr_item.val, addr_item.width, inst.arg1 != 0);
                if (mptr->is_valid_index(idx)) {
                    size_t off = mptr->to_word_offset(idx);
                    uint64_t mask = (mptr->word_width >= 64) ? ~0ULL : ((1ULL << mptr->word_width) - 1);
                    staged_mem_nbas[num_staged_mem_nbas++] = {inst.arg0, static_cast<int64_t>(off), val_item.val & mask, mptr->word_width, 0, 0, false};
                }
                pc++;
                break;
            }
            case Opcode::NBA_MEM_SLICE: {
                if (sp < 2 || num_staged_mem_nbas >= 64 || inst.arg0 >= bp.compiled_body.mem_table.size()) goto fail;
                auto val_item = stack[--sp];
                auto addr_item = stack[--sp];
                MemoryArray* mptr = bp.compiled_body.mem_table[inst.arg0].ptr;
                if (!mptr || mptr->word_width > 64) goto fail;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                bool addr_signed = (inst.arg1 >> 16) != 0;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                int64_t idx = sign_extend_u64_idx(addr_item.val, addr_item.width, addr_signed);
                if (mptr->is_valid_index(idx)) {
                    size_t off = mptr->to_word_offset(idx);
                    uint64_t smask = (slice_w >= 64) ? ~0ULL : ((1ULL << slice_w) - 1);
                    staged_mem_nbas[num_staged_mem_nbas++] = {inst.arg0, static_cast<int64_t>(off), val_item.val & smask, slice_w, lsb, slice_w, true};
                }
                pc++;
                break;
            }
            case Opcode::JUMP: {
                int32_t offset = (int32_t)inst.arg0;
                if (offset < 0 && ++loop_guard > 100000) goto fail;
                pc = (size_t)((int64_t)pc + offset);
                break;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (sp < 1) goto fail;
                auto cond = stack[--sp];
                if (cond.val == 0) {
                    int32_t offset = (int32_t)inst.arg0;
                    pc = (size_t)((int64_t)pc + offset);
                } else {
                    pc++;
                }
                break;
            }
            case Opcode::DONE: {
                pc = instructions.size();
                break;
            }
            default:
                goto fail;
        }
    }

    // Success! Commit all stores
    for (int i = 0; i < num_undos; ++i) {
        uint32_t tid = undo_log[i].net_id;
        auto& target_net = engine.netlist[tid];
        if (target_net.value.aval != undo_log[i].old_value.aval ||
            target_net.value.bval != undo_log[i].old_value.bval) {
            LogicVal final_val = target_net.value;
            target_net.value = undo_log[i].old_value;
            target_net.set(final_val);
            if (tid < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[tid]) {
                    if (other_id != tid && other_id < engine.netlist.size()) {
                        engine.netlist[other_id].set(final_val);
                    }
                }
            }
            notify_net_changed(tid);
        }
    }
    for (int i = 0; i < num_staged_nbas; ++i) {
        const auto& sn = staged_nbas[i];
        mark_nba_queued(sn.net_id);
        nba_queue.push_back({sn.net_id, LogicVal::from_u64_2state(sn.val, sn.width, sn.is_signed), sn.offset, sn.slice_width, sn.is_slice});
    }
    for (int i = 0; i < num_staged_mem_nbas; ++i) {
        const auto& sm = staged_mem_nbas[i];
        const auto& mref = bp.compiled_body.mem_table[sm.mem_idx];
        nba_mem_queue.push_back({mref.scoped_name, sm.word_off, LogicVal::from_u64_2state(sm.val, sm.width, false), sm.offset, sm.slice_width, sm.is_slice, mref.ptr});
    }
    return true;

fail:
    for (int i = 0; i < num_undos; ++i) {
        engine.netlist[undo_log[i].net_id].value = undo_log[i].old_value;
    }
    return false;
}

void StratifiedScheduler::execute_process_bytecode_logicval(BoundProcess& bp) {
    const auto& instructions = bp.compiled_body.instructions;
    LogicVal stack[128];
    int sp = 0;
    LogicVal locals[32];
    uint64_t loop_guard = 0;

    size_t pc = 0;
    while (pc < instructions.size()) {
        const auto& inst = instructions[pc];
        switch (inst.op) {
            case Opcode::PUSH_NET_VAL:
            case Opcode::PUSH_NET_U64: {
                if (inst.arg0 >= engine.netlist.size() || sp >= 128) return;
                stack[sp++] = engine.netlist[inst.arg0].value;
                pc++;
                break;
            }
            case Opcode::PUSH_CONST_VAL:
            case Opcode::PUSH_CONST_U64: {
                if (sp >= 128) return;
                stack[sp++] = inst.imm_val;
                pc++;
                break;
            }
            case Opcode::LOAD_LOCAL: {
                if (inst.arg0 >= 32 || sp >= 128) return;
                stack[sp++] = locals[inst.arg0];
                pc++;
                break;
            }
            case Opcode::STORE_LOCAL: {
                if (sp < 1 || inst.arg0 >= 32) return;
                LogicVal v = std::move(stack[--sp]);
                uint32_t lw = inst.arg1;
                bool is_s = (inst.imm64 != 0);
                locals[inst.arg0] = (v.width == lw && v.is_signed == is_s) ? std::move(v) : LogicOps::cast_width(v, lw, is_s);
                pc++;
                break;
            }
            case Opcode::LOAD_MEM_WORD: {
                if (sp < 1 || inst.arg0 >= bp.compiled_body.mem_table.size() || sp >= 128) return;
                LogicVal addr_v = std::move(stack[--sp]);
                MemoryArray* mptr = bp.compiled_body.mem_table[inst.arg0].ptr;
                if (!mptr) return;
                if (addr_v.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(mptr->word_width);
                } else {
                    int64_t idx = sign_extend_u64_idx(addr_v.aval, addr_v.width, inst.arg1 != 0);
                    stack[sp++] = mptr->get_word(idx);
                }
                pc++;
                break;
            }
            case Opcode::ADD: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ext_a = (a.width != w) ? LogicOps::cast_width(a, w, expr_signed) : a;
                LogicVal ext_b = (b.width != w) ? LogicOps::cast_width(b, w, expr_signed) : b;
                if (ext_a.is_unknown() || ext_b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, ext_a.aval + ext_b.aval, expr_signed);
                }
                pc++;
                break;
            }
            case Opcode::SUB: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ext_a = (a.width != w) ? LogicOps::cast_width(a, w, expr_signed) : a;
                LogicVal ext_b = (b.width != w) ? LogicOps::cast_width(b, w, expr_signed) : b;
                if (ext_a.is_unknown() || ext_b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, ext_a.aval - ext_b.aval, expr_signed);
                }
                pc++;
                break;
            }
            case Opcode::MUL: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                bool expr_signed = (inst.arg1 != 0);
                uint32_t w = std::min(64U, a.width + b.width);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(w);
                } else {
                    stack[sp++] = LogicVal::make_known(w, a.aval * b.aval, expr_signed);
                }
                pc++;
                break;
            }
            case Opcode::DIV: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown() || b.aval == 0) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    stack[sp++] = LogicVal::make_known(a.width, a.aval / b.aval, inst.arg1 != 0);
                }
                pc++;
                break;
            }
            case Opcode::MOD: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown() || b.aval == 0) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    stack[sp++] = LogicVal::make_known(a.width, a.aval % b.aval, inst.arg1 != 0);
                }
                pc++;
                break;
            }
            case Opcode::AND: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_and(a, b);
                pc++;
                break;
            }
            case Opcode::OR: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_or(a, b);
                pc++;
                break;
            }
            case Opcode::XOR: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_xor(a, b);
                pc++;
                break;
            }
            case Opcode::XNOR: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_not(LogicOps::bitwise_xor(a, b));
                pc++;
                break;
            }
            case Opcode::SHL: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::shift_left(a, b);
                pc++;
                break;
            }
            case Opcode::SHR: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::shift_right(a, b);
                pc++;
                break;
            }
            case Opcode::SRA: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::arith_shift_right(a, b, inst.arg1 != 0);
                pc++;
                break;
            }
            case Opcode::EQ: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ea = (a.width != w) ? LogicOps::cast_width(a, w, false) : a;
                LogicVal eb = (b.width != w) ? LogicOps::cast_width(b, w, false) : b;
                stack[sp++] = LogicOps::logical_eq(ea, eb);
                pc++;
                break;
            }
            case Opcode::NE: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                uint32_t w = std::max(a.width, b.width);
                LogicVal ea = (a.width != w) ? LogicOps::cast_width(a, w, false) : a;
                LogicVal eb = (b.width != w) ? LogicOps::cast_width(b, w, false) : b;
                stack[sp++] = LogicOps::logical_neq(ea, eb);
                pc++;
                break;
            }
            case Opcode::CASE_EQ: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::case_eq(a, b);
                pc++;
                break;
            }
            case Opcode::CASE_NE: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::case_neq(a, b);
                pc++;
                break;
            }
            case Opcode::LT: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() < b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval < b.aval) ? 1 : 0);
                }
                pc++;
                break;
            }
            case Opcode::LE: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() <= b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval <= b.aval) ? 1 : 0);
                }
                pc++;
                break;
            }
            case Opcode::GT: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() > b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval > b.aval) ? 1 : 0);
                }
                pc++;
                break;
            }
            case Opcode::GE: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else if (inst.arg1 != 0) {
                    stack[sp++] = LogicVal::make_known(1, (a.to_signed() >= b.to_signed()) ? 1 : 0);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval >= b.aval) ? 1 : 0);
                }
                pc++;
                break;
            }
            case Opcode::LOGIC_AND: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (!a.is_unknown() && a.aval == 0) {
                    stack[sp++] = LogicVal::make_known(1, 0);
                } else if (!b.is_unknown() && b.aval == 0) {
                    stack[sp++] = LogicVal::make_known(1, 0);
                } else if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, 1);
                }
                pc++;
                break;
            }
            case Opcode::LOGIC_OR: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                if (!a.is_unknown() && a.aval != 0) {
                    stack[sp++] = LogicVal::make_known(1, 1);
                } else if (!b.is_unknown() && b.aval != 0) {
                    stack[sp++] = LogicVal::make_known(1, 1);
                } else if (a.is_unknown() || b.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, 0);
                }
                pc++;
                break;
            }
            case Opcode::NOT: {
                if (sp < 1) return;
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(1);
                } else {
                    stack[sp++] = LogicVal::make_known(1, (a.aval == 0) ? 1 : 0);
                }
                pc++;
                break;
            }
            case Opcode::BIT_NOT: {
                if (sp < 1) return;
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::bitwise_not(a);
                pc++;
                break;
            }
            case Opcode::NEG: {
                if (sp < 1) return;
                LogicVal a = std::move(stack[--sp]);
                if (a.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(a.width);
                } else {
                    uint64_t mask = (a.width >= 64) ? ~0ULL : ((1ULL << a.width) - 1);
                    uint64_t neg_a = (~a.aval + 1) & mask;
                    stack[sp++] = LogicVal(a.width, neg_a, 0, true);
                }
                pc++;
                break;
            }
            case Opcode::RED_AND: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_and(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::RED_NAND: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_nand(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::RED_OR: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_or(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::RED_NOR: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_nor(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::RED_XOR: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_xor(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::RED_XNOR: {
                if (sp < 1) return;
                stack[sp - 1] = LogicOps::reduce_xnor(stack[sp - 1]);
                pc++;
                break;
            }
            case Opcode::TERNARY_MUX: {
                if (sp < 3) return;
                LogicVal f_val = std::move(stack[--sp]);
                LogicVal t_val = std::move(stack[--sp]);
                LogicVal cond  = std::move(stack[--sp]);
                stack[sp++] = LogicOps::ternary(cond, t_val, f_val);
                pc++;
                break;
            }
            case Opcode::EXTRACT_SLICE: {
                if (sp < 1) return;
                LogicVal v = std::move(stack[--sp]);
                uint32_t slice_w = inst.arg0;
                uint32_t lsb = inst.arg1;
                stack[sp++] = v.extract_slice(lsb, slice_w);
                pc++;
                break;
            }
            case Opcode::EXTRACT_DYN_SLICE: {
                if (sp < 2) return;
                LogicVal idx_v = std::move(stack[--sp]);
                LogicVal v = std::move(stack[--sp]);
                uint32_t slice_w = inst.arg0;
                if (idx_v.is_unknown()) {
                    stack[sp++] = LogicVal::make_x(slice_w);
                } else {
                    int64_t idx = sign_extend_u64_idx(idx_v.aval, idx_v.width, (inst.arg1 & 8U) != 0);
                    int64_t lsb = 0;
                    if (!compute_dyn_slice_lsb(idx, slice_w, inst.arg1, inst.imm64, lsb) || static_cast<uint64_t>(lsb) >= v.width) {
                        stack[sp++] = LogicVal::make_x(slice_w);
                    } else {
                        stack[sp++] = v.extract_slice(static_cast<uint32_t>(lsb), slice_w);
                    }
                }
                pc++;
                break;
            }
            case Opcode::CONCAT: {
                uint32_t count = inst.arg0;
                if ((uint32_t)sp < count) return;
                uint32_t total_w = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    total_w += stack[sp - count + i].width;
                }
                if (total_w <= 64) {
                    uint64_t new_a = 0;
                    uint64_t new_b = 0;
                    int shift = (int)total_w;
                    for (uint32_t i = 0; i < count; ++i) {
                        const auto& v = stack[sp - count + i];
                        shift -= v.width;
                        uint64_t mask = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                        if (shift >= 0) {
                            new_a |= ((v.aval & mask) << shift);
                            new_b |= ((v.bval & mask) << shift);
                        }
                    }
                    sp -= count;
                    stack[sp++] = LogicVal(total_w, new_a, new_b);
                } else {
                    LogicVal res(total_w, 0, 0);
                    uint32_t cur_offset = 0;
                    for (int i = (int)count - 1; i >= 0; --i) {
                        const auto& v = stack[sp - count + i];
                        res.deposit_slice(cur_offset, v.width, v);
                        cur_offset += v.width;
                    }
                    sp -= count;
                    stack[sp++] = std::move(res);
                }
                pc++;
                break;
            }
            case Opcode::REPLICATE: {
                if (sp < 1) return;
                LogicVal v = std::move(stack[--sp]);
                uint32_t rep_cnt = inst.arg0;
                uint32_t total_w = v.width * rep_cnt;
                if (total_w == 0) {
                    stack[sp++] = LogicVal(1, 0, 0);
                } else if (total_w <= 64 && v.width <= 64) {
                    uint64_t m = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
                    uint64_t ua = v.aval & m;
                    uint64_t ub = v.bval & m;
                    uint64_t ra = 0, rb = 0;
                    for (uint32_t i = 0; i < rep_cnt; ++i) {
                        ra = (ra << v.width) | ua;
                        rb = (rb << v.width) | ub;
                    }
                    stack[sp++] = LogicVal(total_w, ra, rb);
                } else {
                    LogicVal res(total_w, 0, 0);
                    for (uint32_t i = 0; i < rep_cnt; ++i) {
                        res.deposit_slice(i * v.width, v.width, v);
                    }
                    stack[sp++] = std::move(res);
                }
                pc++;
                break;
            }
            case Opcode::CAST: {
                if (sp < 1) return;
                LogicVal v = std::move(stack[--sp]);
                uint32_t tw = inst.arg0 > 0 ? inst.arg0 : v.width;
                bool is_sgn = (inst.arg1 != 0);
                LogicVal res = (v.width != tw) ? LogicOps::cast_width(v, tw, is_sgn) : v;
                res.is_signed = is_sgn;
                stack[sp++] = std::move(res);
                pc++;
                break;
            }
            case Opcode::CASEZ_EQ: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::casez_eq(a, b);
                pc++;
                break;
            }
            case Opcode::CASEX_EQ: {
                if (sp < 2) return;
                LogicVal b = std::move(stack[--sp]);
                LogicVal a = std::move(stack[--sp]);
                stack[sp++] = LogicOps::casex_eq(a, b);
                pc++;
                break;
            }
            case Opcode::STORE_NET_SLICE: {
                if (sp < 1) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (target_id < engine.netlist.size()) {
                    auto& target_net = engine.netlist[target_id];
                    if (!target_net.has_procedural_assign) {
                        LogicVal old_v = target_net.value;
                        LogicVal new_v = old_v;
                        LogicVal casted_rhs = (rhs_val.width == slice_w) ? rhs_val : LogicOps::cast_width(rhs_val, slice_w, rhs_val.is_signed);
                        new_v.deposit_slice(lsb, slice_w, casted_rhs);
                        target_net.set(new_v);
                        if (target_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[target_id]) {
                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(new_v);
                                }
                            }
                        }
                        if (target_net.value != old_v) {
                            notify_net_changed(target_id);
                        }
                    }
                }
                pc++;
                break;
            }
            case Opcode::STORE_NET_U64:
            case Opcode::STORE_NET_VAL: {
                if (sp < 1) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                uint32_t target_id = inst.arg0;
                if (target_id < engine.netlist.size()) {
                    auto& target_net = engine.netlist[target_id];
                    if (!target_net.has_procedural_assign) {
                        LogicVal old_v = target_net.value;
                        LogicVal casted = (target_net.type_name == "string" || rhs_val.is_string ||
                                           target_net.type_name == "real" || target_net.type_name == "shortreal")
                            ? rhs_val
                            : (target_net.width == rhs_val.width && target_net.is_signed == rhs_val.is_signed)
                                ? rhs_val
                                : LogicOps::cast_width(rhs_val, target_net.width, target_net.is_signed && rhs_val.is_signed);
                        target_net.set(casted);
                        if (target_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[target_id]) {
                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(casted);
                                }
                            }
                        }
                        if (target_net.value != old_v) {
                            notify_net_changed(target_id);
                        }
                    }
                }
                pc++;
                break;
            }
            case Opcode::NBA_NET_SLICE: {
                if (sp < 1) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (target_id < engine.netlist.size()) {
                    const auto& target_net = engine.netlist[target_id];
                    if (!target_net.has_procedural_assign) {
                        LogicVal casted_rhs = (rhs_val.width == slice_w) ? rhs_val : LogicOps::cast_width(rhs_val, slice_w, rhs_val.is_signed);
                        mark_nba_queued(target_id);
                        nba_queue.push_back({target_id, std::move(casted_rhs), lsb, slice_w, true});
                    }
                }
                pc++;
                break;
            }
            case Opcode::NBA_NET_U64:
            case Opcode::NBA_NET_VAL: {
                if (sp < 1) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                uint32_t target_id = inst.arg0;
                if (target_id < engine.netlist.size()) {
                    const auto& target_net = engine.netlist[target_id];
                    if (!target_net.has_procedural_assign) {
                        LogicVal casted = (target_net.type_name == "string" || rhs_val.is_string ||
                                           target_net.type_name == "real" || target_net.type_name == "shortreal")
                            ? rhs_val
                            : (target_net.width == rhs_val.width && target_net.is_signed == rhs_val.is_signed)
                                ? rhs_val
                                : LogicOps::cast_width(rhs_val, target_net.width, target_net.is_signed && rhs_val.is_signed);
                        mark_nba_queued(target_id);
                        nba_queue.push_back({target_id, std::move(casted), 0, 0, false});
                    }
                }
                pc++;
                break;
            }
            case Opcode::STORE_NET_DYN_SLICE:
            case Opcode::NBA_NET_DYN_SLICE: {
                if (sp < 2) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                LogicVal idx_val = std::move(stack[--sp]);
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                uint32_t flags = (inst.arg1 >> 16) & 0xFFFFU;
                if (target_id < engine.netlist.size() && !idx_val.is_unknown()) {
                    auto& target_net = engine.netlist[target_id];
                    int64_t idx = sign_extend_u64_idx(idx_val.aval, idx_val.width, (flags & 8U) != 0);
                    int64_t lsb = 0;
                    if (compute_dyn_slice_lsb(idx, slice_w, flags, inst.imm64, lsb) && lsb < target_net.width && !target_net.has_procedural_assign) {
                        LogicVal casted_rhs = (rhs_val.width == slice_w) ? rhs_val : LogicOps::cast_width(rhs_val, slice_w, rhs_val.is_signed);
                        if (inst.op == Opcode::NBA_NET_DYN_SLICE) {
                            mark_nba_queued(target_id);
                            nba_queue.push_back({target_id, std::move(casted_rhs), static_cast<uint32_t>(lsb), slice_w, true});
                        } else {
                            LogicVal old_v = target_net.value;
                            LogicVal new_v = old_v;
                            new_v.deposit_slice(static_cast<uint32_t>(lsb), slice_w, casted_rhs);
                            target_net.set(new_v);
                            if (target_id < engine.alias_members.size()) {
                                for (size_t other_id : engine.alias_members[target_id]) {
                                    if (other_id != target_id && other_id < engine.netlist.size()) {
                                        engine.netlist[other_id].set(new_v);
                                    }
                                }
                            }
                            if (target_net.value != old_v) notify_net_changed(target_id);
                        }
                    }
                }
                pc++;
                break;
            }
            case Opcode::STORE_MEM_WORD:
            case Opcode::NBA_MEM_WORD: {
                if (sp < 2 || inst.arg0 >= bp.compiled_body.mem_table.size()) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                LogicVal addr_val = std::move(stack[--sp]);
                const auto& mref = bp.compiled_body.mem_table[inst.arg0];
                MemoryArray* mptr = mref.ptr;
                if (mptr && !addr_val.is_unknown()) {
                    int64_t idx = sign_extend_u64_idx(addr_val.aval, addr_val.width, inst.arg1 != 0);
                    if (mptr->is_valid_index(idx)) {
                        size_t off = mptr->to_word_offset(idx);
                        LogicVal casted = (rhs_val.width == mptr->word_width) ? rhs_val : LogicOps::cast_width(rhs_val, mptr->word_width, rhs_val.is_signed);
                        if (inst.op == Opcode::NBA_MEM_WORD) {
                            nba_mem_queue.push_back({mref.scoped_name, static_cast<int64_t>(off), std::move(casted), 0, 0, false, mptr});
                        } else {
                            LogicVal old_v = mptr->get_raw_word(off);
                            mptr->set_raw_word(off, casted);
                            if (mptr->get_raw_word(off) != old_v) notify_mem_changed(mref.scoped_name);
                        }
                    }
                }
                pc++;
                break;
            }
            case Opcode::STORE_MEM_SLICE:
            case Opcode::NBA_MEM_SLICE: {
                if (sp < 2 || inst.arg0 >= bp.compiled_body.mem_table.size()) return;
                LogicVal rhs_val = std::move(stack[--sp]);
                LogicVal addr_val = std::move(stack[--sp]);
                const auto& mref = bp.compiled_body.mem_table[inst.arg0];
                MemoryArray* mptr = mref.ptr;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                bool addr_signed = (inst.arg1 >> 16) != 0;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (mptr && !addr_val.is_unknown()) {
                    int64_t idx = sign_extend_u64_idx(addr_val.aval, addr_val.width, addr_signed);
                    if (mptr->is_valid_index(idx)) {
                        size_t off = mptr->to_word_offset(idx);
                        LogicVal casted = (rhs_val.width == slice_w) ? rhs_val : LogicOps::cast_width(rhs_val, slice_w, rhs_val.is_signed);
                        if (inst.op == Opcode::NBA_MEM_SLICE) {
                            nba_mem_queue.push_back({mref.scoped_name, static_cast<int64_t>(off), std::move(casted), lsb, slice_w, true, mptr});
                        } else {
                            LogicVal old_v = mptr->get_raw_word(off);
                            LogicVal cur = old_v;
                            cur.deposit_slice(lsb, slice_w, casted);
                            mptr->set_raw_word(off, cur);
                            if (mptr->get_raw_word(off) != old_v) notify_mem_changed(mref.scoped_name);
                        }
                    }
                }
                pc++;
                break;
            }
            case Opcode::JUMP: {
                int32_t offset = (int32_t)inst.arg0;
                if (offset < 0 && ++loop_guard > 2000000) return;
                pc = (size_t)((int64_t)pc + offset);
                break;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (sp < 1) return;
                LogicVal cond = std::move(stack[--sp]);
                if (!cond.to_bool()) {
                    int32_t offset = (int32_t)inst.arg0;
                    pc = (size_t)((int64_t)pc + offset);
                } else {
                    pc++;
                }
                break;
            }
            case Opcode::DONE: {
                return;
            }
            default:
                pc++;
                break;
        }
    }
}

void StratifiedScheduler::execute_comb_proc_bytecode(BoundProcess& bp) {
    if (bp.compiled_body.is_pure_2state_64) {
        if (execute_process_bytecode_2state_64(bp)) {
            return;
        }
    }
    execute_process_bytecode_logicval(bp);
}

