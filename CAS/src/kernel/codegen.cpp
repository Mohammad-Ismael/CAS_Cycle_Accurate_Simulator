#include "kernel/codegen.hpp"
#include "kernel/codegen_ext.hpp"
#include "kernel/ast_codegen.hpp"
#include "kernel/elaborator.hpp"
#include "kernel/bytecode.hpp"
#include "frontend/ast_stmt.hpp"
#include "frontend/ast_expr.hpp"
#include "engine.hpp"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>
#include <queue>

namespace {

struct StackElem {
    std::string expr;
    uint32_t width = 0;
    bool is_signed = false;
};

static std::string mask_u64_str(uint32_t width) {
    if (width >= 64) return "0xFFFFFFFFFFFFFFFFULL";
    if (width == 0) return "0x0ULL";
    uint64_t m = (1ULL << width) - 1ULL;
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << m << "ULL";
    return oss.str();
}

static bool eval_expr_opcode(const BytecodeInst& inst, std::vector<StackElem>& stack,
                             size_t num_nets, const std::vector<Net>* netlist,
                             const std::string& net_arr_name = "nets") {
    switch (inst.op) {
        case Opcode::PUSH_NET_VAL:
        case Opcode::PUSH_NET_U64: {
            uint32_t net_id = inst.arg0;
            if (net_id >= num_nets) return false;
            uint32_t w = inst.arg1;
            bool s = false;
            if (netlist && net_id < netlist->size()) {
                w = (*netlist)[net_id].width;
                s = (*netlist)[net_id].is_signed;
            }
            stack.push_back({net_arr_name + "[" + std::to_string(net_id) + "]", w, s});
            return true;
        }
        case Opcode::PUSH_CONST_VAL: {
            if (inst.imm_val.bval != 0 || !inst.imm_val.wide_bval.empty() || inst.imm_val.width > 64) return false;
            uint32_t w = inst.arg0;
            bool s = (inst.arg1 != 0);
            std::ostringstream oss;
            oss << "0x" << std::hex << std::uppercase << inst.imm64 << "ULL";
            stack.push_back({oss.str(), w, s});
            return true;
        }
        case Opcode::PUSH_CONST_U64: {
            uint32_t w = inst.arg0;
            bool s = (inst.arg1 != 0);
            std::ostringstream oss;
            oss << "0x" << std::hex << std::uppercase << inst.imm64 << "ULL";
            stack.push_back({oss.str(), w, s});
            return true;
        }
        case Opcode::LOAD_LOCAL: {
            if (inst.arg0 >= 32) return false;
            stack.push_back({"loc[" + std::to_string(inst.arg0) + "]", inst.arg1, false});
            return true;
        }
        case Opcode::ADD: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
            stack.push_back({"((" + a.expr + " + " + b.expr + ") & " + mask_u64_str(w) + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::SUB: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::min(64U, std::max(a.width, b.width) + 1);
            stack.push_back({"((" + a.expr + " - " + b.expr + ") & " + mask_u64_str(w) + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::MUL: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::min(64U, a.width + b.width);
            stack.push_back({"((" + a.expr + " * " + b.expr + ") & " + mask_u64_str(w) + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::DIV: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + b.expr + " != 0ULL ? ((" + a.expr + " / " + b.expr + ") & " + mask_u64_str(a.width) + ") : 0ULL)",
                             a.width, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::MOD: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + b.expr + " != 0ULL ? ((" + a.expr + " % " + b.expr + ") & " + mask_u64_str(a.width) + ") : 0ULL)",
                             a.width, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::AND: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"(" + a.expr + " & " + b.expr + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::OR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"(" + a.expr + " | " + b.expr + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::XOR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"(" + a.expr + " ^ " + b.expr + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::XNOR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"((~(" + a.expr + " ^ " + b.expr + ")) & " + mask_u64_str(w) + ")", w, a.is_signed && b.is_signed});
            return true;
        }
        case Opcode::SHL: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + b.expr + " >= " + std::to_string(a.width) + "ULL ? 0ULL : ((" + a.expr + " << " + b.expr + ") & " + mask_u64_str(a.width) + "))",
                             a.width, a.is_signed});
            return true;
        }
        case Opcode::SHR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + b.expr + " >= " + std::to_string(a.width) + "ULL ? 0ULL : (" + a.expr + " >> " + b.expr + "))",
                             a.width, a.is_signed});
            return true;
        }
        case Opcode::SRA: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            bool is_s = (inst.arg1 != 0);
            stack.push_back({"cas_sra64(" + a.expr + ", " + std::to_string(a.width) + ", " + b.expr + ", " + (is_s ? "true" : "false") + ")",
                             a.width, a.is_signed});
            return true;
        }
        case Opcode::EQ:
        case Opcode::CASE_EQ:
        case Opcode::CASEZ_EQ:
        case Opcode::CASEX_EQ: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + a.expr + " == " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::NE:
        case Opcode::CASE_NE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + a.expr + " != " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::LT: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            bool is_s = (inst.arg1 != 0);
            if (is_s) {
                std::string sa = (a.width < 64) ? "cas_sign_extend64(" + a.expr + ", " + std::to_string(a.width) + ", 64)" : a.expr;
                std::string sb = (b.width < 64) ? "cas_sign_extend64(" + b.expr + ", " + std::to_string(b.width) + ", 64)" : b.expr;
                stack.push_back({"((int64_t)(" + sa + ") < (int64_t)(" + sb + ") ? 1ULL : 0ULL)", 1, false});
            } else {
                stack.push_back({"(" + a.expr + " < " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            }
            return true;
        }
        case Opcode::LE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            bool is_s = (inst.arg1 != 0);
            if (is_s) {
                std::string sa = (a.width < 64) ? "cas_sign_extend64(" + a.expr + ", " + std::to_string(a.width) + ", 64)" : a.expr;
                std::string sb = (b.width < 64) ? "cas_sign_extend64(" + b.expr + ", " + std::to_string(b.width) + ", 64)" : b.expr;
                stack.push_back({"((int64_t)(" + sa + ") <= (int64_t)(" + sb + ") ? 1ULL : 0ULL)", 1, false});
            } else {
                stack.push_back({"(" + a.expr + " <= " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            }
            return true;
        }
        case Opcode::GT: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            bool is_s = (inst.arg1 != 0);
            if (is_s) {
                std::string sa = (a.width < 64) ? "cas_sign_extend64(" + a.expr + ", " + std::to_string(a.width) + ", 64)" : a.expr;
                std::string sb = (b.width < 64) ? "cas_sign_extend64(" + b.expr + ", " + std::to_string(b.width) + ", 64)" : b.expr;
                stack.push_back({"((int64_t)(" + sa + ") > (int64_t)(" + sb + ") ? 1ULL : 0ULL)", 1, false});
            } else {
                stack.push_back({"(" + a.expr + " > " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            }
            return true;
        }
        case Opcode::GE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            bool is_s = (inst.arg1 != 0);
            if (is_s) {
                std::string sa = (a.width < 64) ? "cas_sign_extend64(" + a.expr + ", " + std::to_string(a.width) + ", 64)" : a.expr;
                std::string sb = (b.width < 64) ? "cas_sign_extend64(" + b.expr + ", " + std::to_string(b.width) + ", 64)" : b.expr;
                stack.push_back({"((int64_t)(" + sa + ") >= (int64_t)(" + sb + ") ? 1ULL : 0ULL)", 1, false});
            } else {
                stack.push_back({"(" + a.expr + " >= " + b.expr + " ? 1ULL : 0ULL)", 1, false});
            }
            return true;
        }
        case Opcode::LOGIC_AND: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " != 0ULL && " + b.expr + " != 0ULL) ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::LOGIC_OR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " != 0ULL || " + b.expr + " != 0ULL) ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::NOT: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(" + a.expr + " == 0ULL ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::BIT_NOT: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((~" + a.expr + ") & " + mask_u64_str(a.width) + ")", a.width, a.is_signed});
            return true;
        }
        case Opcode::NEG: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((~" + a.expr + " + 1ULL) & " + mask_u64_str(a.width) + ")", a.width, true});
            return true;
        }
        case Opcode::RED_AND: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " & " + mask_u64_str(a.width) + ") == " + mask_u64_str(a.width) +
                             (a.width > 0 ? " ? 1ULL : 0ULL)" : " ? 0ULL : 0ULL)"), 1, false});
            return true;
        }
        case Opcode::RED_NAND: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " & " + mask_u64_str(a.width) + ") == " + mask_u64_str(a.width) +
                             (a.width > 0 ? " ? 0ULL : 1ULL)" : " ? 1ULL : 1ULL)"), 1, false});
            return true;
        }
        case Opcode::RED_OR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " & " + mask_u64_str(a.width) + ") != 0ULL ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::RED_NOR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"((" + a.expr + " & " + mask_u64_str(a.width) + ") == 0ULL ? 1ULL : 0ULL)", 1, false});
            return true;
        }
        case Opcode::RED_XOR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_parity64(" + a.expr + " & " + mask_u64_str(a.width) + ")", 1, false});
            return true;
        }
        case Opcode::RED_XNOR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"(cas_parity64(" + a.expr + " & " + mask_u64_str(a.width) + ") ^ 1ULL)", 1, false});
            return true;
        }
        case Opcode::TERNARY_MUX: {
            if (stack.size() < 3) return false;
            auto f = stack.back(); stack.pop_back();
            auto t = stack.back(); stack.pop_back();
            auto c = stack.back(); stack.pop_back();
            uint32_t w = std::max(t.width, f.width);
            stack.push_back({"(" + c.expr + " != 0ULL ? " + t.expr + " : " + f.expr + ")", w, t.is_signed && f.is_signed});
            return true;
        }
        case Opcode::EXTRACT_SLICE: {
            if (stack.empty()) return false;
            auto v = stack.back(); stack.pop_back();
            uint32_t slice_w = inst.arg0;
            uint32_t lsb = inst.arg1;
            stack.push_back({"(" + std::to_string(lsb) + "ULL >= 64ULL ? 0ULL : ((" + v.expr + " >> " +
                             std::to_string(lsb) + "ULL) & " + mask_u64_str(slice_w) + "))", slice_w, false});
            return true;
        }
        case Opcode::EXTRACT_DYN_SLICE: {
            if (stack.size() < 2) return false;
            auto idx = stack.back(); stack.pop_back();
            auto v = stack.back(); stack.pop_back();
            uint32_t slice_w = inst.arg0;
            std::ostringstream oss;
            oss << "cas_extract_dyn_slice64(" << v.expr << ", " << v.width << "U, "
                << idx.expr << ", " << idx.width << "U, " << slice_w << "U, "
                << inst.arg1 << "U, 0x" << std::hex << std::uppercase << inst.imm64 << "ULL)";
            stack.push_back({oss.str(), slice_w, false});
            return true;
        }
        case Opcode::REPLICATE: {
            if (stack.empty()) return false;
            auto v = stack.back(); stack.pop_back();
            uint32_t cnt = inst.arg0;
            uint32_t tot_w = v.width * cnt;
            if (tot_w > 64) return false;
            stack.push_back({"cas_replicate64(" + v.expr + ", " + std::to_string(v.width) + "U, " + std::to_string(cnt) + "U)", tot_w, false});
            return true;
        }
        case Opcode::CAST: {
            if (stack.empty()) return false;
            auto v = stack.back(); stack.pop_back();
            uint32_t tw = inst.arg0;
            bool ts = (inst.arg1 != 0);
            if (tw > 64) return false;
            std::string expr = v.expr;
            if (ts && v.width < tw && v.width > 0) {
                expr = "cas_sign_extend64(" + expr + ", " + std::to_string(v.width) + ", " + std::to_string(tw) + ")";
            }
            expr = "(" + expr + " & " + mask_u64_str(tw) + ")";
            stack.push_back({expr, tw, ts});
            return true;
        }
        case Opcode::CONCAT: {
            uint32_t count = inst.arg0;
            uint32_t tot_w = inst.arg1;
            if (stack.size() < count || tot_w > 64) return false;
            std::vector<StackElem> elems(count);
            for (int i = (int)count - 1; i >= 0; --i) {
                elems[i] = stack.back();
                stack.pop_back();
            }
            std::string cat_expr = "((uint64_t)(" + elems[0].expr + " & " + mask_u64_str(elems[0].width) + "))";
            for (size_t i = 1; i < count; ++i) {
                cat_expr = "(((" + cat_expr + " << " + std::to_string(elems[i].width) + "ULL) | ((uint64_t)(" +
                           elems[i].expr + " & " + mask_u64_str(elems[i].width) + "))))";
            }
            stack.push_back({cat_expr, tot_w, false});
            return true;
        }
        default:
            return false;
    }
}

static bool decompile_rca(const ResolvedContinuousAssign& rca, size_t id, size_t num_nets,
                          const std::vector<Net>* netlist, const Engine* eng, std::ostream& out) {
    if (!rca.compiled_expr.is_compiled || !rca.compiled_expr.is_pure_2state_64) return false;
    if (rca.target.net_id >= num_nets || rca.target.width > 64) return false;
    if (rca.target.offset >= 64 || rca.target.offset + rca.target.width > 64) return false;
    uint32_t target_id = rca.target.net_id;
    uint32_t target_w = rca.target.width;
    uint32_t offset = rca.target.offset;
    uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : target_w;
    if (net_w > 64) return false;

    const auto& insts = rca.compiled_expr.instructions;
    bool has_ctrl = (rca.compiled_expr.num_locals > 0);
    for (const auto& inst : insts) {
        if (inst.op == Opcode::JUMP || inst.op == Opcode::JUMP_IF_ZERO) { has_ctrl = true; break; }
    }
    if (!has_ctrl) {
        std::vector<StackElem> stack;
        for (const auto& inst : insts) {
            if (inst.op == Opcode::DONE) break;
            if (!eval_expr_opcode(inst, stack, num_nets, netlist)) return false;
        }
        if (stack.size() != 1) return false;
        auto res = stack.back();
        bool is_signed = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].is_signed : false;
        out << "extern \"C\" void eval_native_rca_" << id << "(uint64_t* __restrict nets) {\n";
        std::string rhs = res.expr;
        if (is_signed && res.width < target_w && res.width > 0) {
            rhs = "cas_sign_extend64(" + rhs + ", " + std::to_string(res.width) + ", " + std::to_string(target_w) + ")";
        }
        rhs = "(" + rhs + ") & " + mask_u64_str(target_w);
        if (offset == 0 && target_w == net_w) {
            out << "  nets[" << target_id << "] = " << rhs << ";\n";
        } else {
            std::string slice_mask = mask_u64_str(target_w);
            if (offset > 0) slice_mask = "(" + slice_mask + " << " + std::to_string(offset) + "ULL)";
            out << "  uint64_t v = " << rhs << ";\n";
            out << "  nets[" << target_id << "] = (nets[" << target_id << "] & ~" << slice_mask << ") | ((v << "
                << offset << "ULL) & " << slice_mask << ");\n";
        }
    } else {
        if (rca.compiled_expr.num_locals > 32) return false;
        std::unordered_set<size_t> jump_targets;
        bool has_back = false;
        for (size_t pc = 0; pc < insts.size(); ++pc) {
            if (insts[pc].op == Opcode::JUMP || insts[pc].op == Opcode::JUMP_IF_ZERO) {
                int64_t t = static_cast<int64_t>(pc) + static_cast<int32_t>(insts[pc].arg0);
                if (t < 0 || static_cast<size_t>(t) > insts.size()) return false;
                if (static_cast<int32_t>(insts[pc].arg0) <= 0) has_back = true;
                jump_targets.insert(static_cast<size_t>(t));
            }
        }
        std::ostringstream body;
        body << "  uint64_t loc[32] = {};\n";
        if (has_back) body << "  uint32_t _loop_guard = 0;\n";
        std::vector<StackElem> stack;
        for (size_t pc = 0; pc < insts.size(); ++pc) {
            if (jump_targets.count(pc)) {
                if (!stack.empty()) return false;
                body << "  L_" << pc << ":;\n";
            }
            const auto& inst = insts[pc];
            if (inst.op == Opcode::JUMP) {
                if (!stack.empty()) return false;
                int32_t off = static_cast<int32_t>(inst.arg0);
                size_t t = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                if (off <= 0) body << "  if (++_loop_guard > 100000U) return;\n";
                body << "  goto L_" << t << ";\n";
            } else if (inst.op == Opcode::JUMP_IF_ZERO) {
                if (stack.empty()) return false;
                auto c = stack.back(); stack.pop_back();
                if (!stack.empty()) return false;
                int32_t off = static_cast<int32_t>(inst.arg0);
                size_t t = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                if (off <= 0) body << "  if (!(" << c.expr << ")) { if (++_loop_guard > 100000U) return; goto L_" << t << "; }\n";
                else body << "  if (!(" << c.expr << ")) goto L_" << t << ";\n";
            } else if (inst.op == Opcode::STORE_LOCAL) {
                if (stack.empty() || inst.arg0 >= 32) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t lw = inst.arg1 ? inst.arg1 : val.width;
                if (lw > 64) return false;
                std::string rhs = val.expr;
                if (inst.imm64 != 0 && val.width < lw && val.width > 0) {
                    rhs = "cas_sign_extend64(" + rhs + ", " + std::to_string(val.width) + ", " + std::to_string(lw) + ")";
                }
                body << "  loc[" << inst.arg0 << "] = (" << rhs << ") & " << mask_u64_str(lw) << ";\n";
            } else if (inst.op == Opcode::DONE) {
                break;
            } else {
                if (!eval_expr_opcode(inst, stack, num_nets, netlist)) return false;
            }
        }
        if (jump_targets.count(insts.size())) body << "  L_" << insts.size() << ":;\n";
        if (stack.size() != 1) return false;
        auto res = stack.back();
        bool is_signed = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].is_signed : false;
        std::string rhs = res.expr;
        if (is_signed && res.width < target_w && res.width > 0) {
            rhs = "cas_sign_extend64(" + rhs + ", " + std::to_string(res.width) + ", " + std::to_string(target_w) + ")";
        }
        rhs = "(" + rhs + ") & " + mask_u64_str(target_w);
        out << "extern \"C\" void eval_native_rca_" << id << "(uint64_t* __restrict nets) {\n";
        out << body.str();
        if (offset == 0 && target_w == net_w) {
            out << "  nets[" << target_id << "] = " << rhs << ";\n";
        } else {
            std::string slice_mask = mask_u64_str(target_w);
            if (offset > 0) slice_mask = "(" + slice_mask + " << " + std::to_string(offset) + "ULL)";
            out << "  uint64_t v = " << rhs << ";\n";
            out << "  nets[" << target_id << "] = (nets[" << target_id << "] & ~" << slice_mask << ") | ((v << "
                << offset << "ULL) & " << slice_mask << ");\n";
        }
    }
    if (eng && target_id < eng->get_canonical_net_map().size()) {
        size_t canon_id = eng->get_canonical_net_map()[target_id];
        if (canon_id != target_id && canon_id < num_nets) {
            out << "  nets[" << canon_id << "] = nets[" << target_id << "];\n";
        }
        if (canon_id < eng->get_alias_members().size()) {
            for (size_t other_id : eng->get_alias_members()[canon_id]) {
                if (other_id != target_id && other_id != canon_id && other_id < num_nets) {
                    out << "  nets[" << other_id << "] = nets[" << target_id << "];\n";
                }
            }
        }
    }
    out << "}\n\n";
    return true;
}

static bool decompile_bytecode_proc_body(const CompiledExpr& compiled, size_t num_nets,
                                       const std::vector<Net>* netlist, bool is_seq,
                                       const std::string& net_arr_name,
                                       std::string& out_body,
                                       std::vector<uint32_t>& out_dst_nets) {
    if (!compiled.is_compiled || !compiled.is_pure_2state_64 || !compiled.mem_table.empty()) return false;
    const auto& insts = compiled.instructions;
    if (insts.empty()) return false;

    std::unordered_set<size_t> jump_targets;
    bool has_back_jump = false;
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        const auto& inst = insts[pc];
        if (inst.op == Opcode::JUMP || inst.op == Opcode::JUMP_IF_ZERO) {
            int64_t target = static_cast<int64_t>(pc) + static_cast<int32_t>(inst.arg0);
            if (target < 0 || static_cast<size_t>(target) > insts.size()) return false;
            if (static_cast<int32_t>(inst.arg0) <= 0) has_back_jump = true;
            jump_targets.insert(static_cast<size_t>(target));
        }
    }

    std::ostringstream body;
    if (compiled.num_locals > 0) {
        body << "  uint64_t loc[32] = {};\n";
    }
    if (has_back_jump) {
        body << "  uint32_t _loop_guard = 0;\n";
    }
    if (is_seq) {
        body << "  struct _StagedNBA { uint32_t dst; uint64_t val; uint64_t mask; };\n";
        body << "  _StagedNBA _nba[64];\n";
        body << "  int _n_nba = 0;\n";
    }

    auto emit_nba_commit = [&]() {
        if (!is_seq) return;
        body << "  for (int _i = 0; _i < _n_nba; ++_i) {\n";
        body << "    uint32_t _d = _nba[_i].dst;\n";
        body << "    uint64_t _m = _nba[_i].mask;\n";
        body << "    next[_d] = (next[_d] & ~_m) | (_nba[_i].val & _m);\n";
        body << "    modified_mask[_d] = 1;\n";
        body << "  }\n";
    };

    std::vector<StackElem> stack;
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        if (jump_targets.count(pc)) {
            if (!stack.empty()) return false;
            body << "  L_" << pc << ":;\n";
        }
        const auto& inst = insts[pc];
        switch (inst.op) {
            case Opcode::JUMP: {
                int32_t off = static_cast<int32_t>(inst.arg0);
                size_t target = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                if (off <= 0) {
                    body << "  if (++_loop_guard > 100000U) return;\n";
                }
                body << "  goto L_" << target << ";\n";
                break;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (stack.empty()) return false;
                auto cond = stack.back(); stack.pop_back();
                int32_t off = static_cast<int32_t>(inst.arg0);
                size_t target = static_cast<size_t>(static_cast<int64_t>(pc) + off);
                if (off <= 0) {
                    body << "  if (!(" << cond.expr << ")) { if (++_loop_guard > 100000U) return; goto L_" << target << "; }\n";
                } else {
                    body << "  if (!(" << cond.expr << ")) goto L_" << target << ";\n";
                }
                break;
            }
            case Opcode::STORE_LOCAL: {
                if (stack.empty() || inst.arg0 >= 32) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t lw = inst.arg1;
                if (lw > 64) return false;
                bool is_s = (inst.imm64 != 0);
                std::string rhs = val.expr;
                if (is_s && val.width < lw && val.width > 0) {
                    rhs = "cas_sign_extend64(" + rhs + ", " + std::to_string(val.width) + ", " + std::to_string(lw) + ")";
                }
                body << "  loc[" << inst.arg0 << "] = (" << rhs << ") & " << mask_u64_str(lw) << ";\n";
                break;
            }
            case Opcode::STORE_NET_U64:
            case Opcode::NBA_NET_U64: {
                bool is_nba = (inst.op == Opcode::NBA_NET_U64);
                if (is_nba != is_seq) return false;
                if (stack.empty()) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t target_id = inst.arg0;
                if (target_id >= num_nets) return false;
                uint32_t target_w = inst.arg1;
                if (target_w > 64) return false;
                uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : target_w;
                if (net_w > 64) return false;
                bool is_s = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].is_signed : (inst.imm64 != 0);
                std::string rhs = val.expr;
                if (is_s && val.width < target_w && val.width > 0) {
                    rhs = "cas_sign_extend64(" + rhs + ", " + std::to_string(val.width) + ", " + std::to_string(target_w) + ")";
                }
                rhs = "(" + rhs + ") & " + mask_u64_str(target_w);
                if (is_nba) {
                    body << "  if (_n_nba >= 64) return;\n";
                    body << "  _nba[_n_nba++] = {" << target_id << "U, (" << rhs << "), " << mask_u64_str(net_w) << "};\n";
                } else {
                    body << "  " << net_arr_name << "[" << target_id << "] = " << rhs << ";\n";
                }
                out_dst_nets.push_back(target_id);
                break;
            }
            case Opcode::STORE_NET_SLICE:
            case Opcode::NBA_NET_SLICE: {
                bool is_nba = (inst.op == Opcode::NBA_NET_SLICE);
                if (is_nba != is_seq) return false;
                if (stack.empty()) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (target_id >= num_nets || slice_w > 64 || lsb >= 64) return false;
                uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : 64;
                if (net_w > 64) return false;
                uint32_t eff_w = std::min(slice_w, net_w - lsb);
                uint64_t smask = (eff_w >= 64) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
                std::ostringstream sm_oss;
                sm_oss << "0x" << std::hex << std::uppercase << (smask << lsb) << "ULL";
                if (is_nba) {
                    body << "  if (_n_nba >= 64) return;\n";
                    body << "  _nba[_n_nba++] = {" << target_id << "U, (((" << val.expr << ") << " << lsb << "U) & " << sm_oss.str() << "), " << sm_oss.str() << "};\n";
                } else {
                    body << "  " << net_arr_name << "[" << target_id << "] = (" << net_arr_name << "[" << target_id << "] & ~" << sm_oss.str()
                         << ") | (((" << val.expr << ") << " << lsb << "U) & " << sm_oss.str() << ");\n";
                }
                out_dst_nets.push_back(target_id);
                break;
            }
            case Opcode::STORE_NET_DYN_SLICE:
            case Opcode::NBA_NET_DYN_SLICE: {
                bool is_nba = (inst.op == Opcode::NBA_NET_DYN_SLICE);
                if (is_nba != is_seq) return false;
                if (stack.size() < 2) return false;
                auto val = stack.back(); stack.pop_back();
                auto idx = stack.back(); stack.pop_back();
                uint32_t target_id = inst.arg0;
                uint32_t slice_w = inst.arg1 & 0xFFFFU;
                uint32_t flags = (inst.arg1 >> 16) & 0xFFFFU;
                if (target_id >= num_nets || slice_w > 64) return false;
                uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : 64;
                if (net_w > 64) return false;
                std::ostringstream imm_oss;
                imm_oss << "0x" << std::hex << std::uppercase << inst.imm64 << "ULL";
                body << "  {\n";
                body << "    int64_t _lsb = 0;\n";
                body << "    if (cas_dyn_slice_lsb(" << idx.expr << ", " << idx.width << "U, " << slice_w << "U, " << flags << "U, " << imm_oss.str() << ", _lsb) && _lsb < " << net_w << ") {\n";
                body << "      uint32_t _ew = (" << slice_w << "U < (uint32_t)(" << net_w << " - _lsb)) ? " << slice_w << "U : (uint32_t)(" << net_w << " - _lsb);\n";
                body << "      uint64_t _sm = (_ew >= 64U) ? ~0ULL : (((1ULL << _ew) - 1ULL) << _lsb);\n";
                if (is_nba) {
                    body << "      if (_n_nba >= 64) return;\n";
                    body << "      _nba[_n_nba++] = {" << target_id << "U, (((" << val.expr << ") << _lsb) & _sm), _sm};\n";
                } else {
                    body << "      " << net_arr_name << "[" << target_id << "] = (" << net_arr_name << "[" << target_id << "] & ~_sm) | (((" << val.expr << ") << _lsb) & _sm);\n";
                }
                body << "    }\n";
                body << "  }\n";
                out_dst_nets.push_back(target_id);
                break;
            }
            case Opcode::STORE_NET_VAL:
            case Opcode::NBA_NET_VAL:
                return false;
            case Opcode::DONE: {
                emit_nba_commit();
                body << "  return;\n";
                break;
            }
            default: {
                if (!eval_expr_opcode(inst, stack, num_nets, netlist, net_arr_name)) return false;
                break;
            }
        }
    }

    if (jump_targets.count(insts.size())) {
        body << "  L_" << insts.size() << ":;\n";
        emit_nba_commit();
        body << "  return;\n";
    }
    if (!stack.empty()) return false;
    out_body = body.str();
    return true;
}

static bool decompile_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                           const std::vector<Net>* netlist, std::ostream& out) {
    if (!bp.proc || bp.proc->type == ProcessType::SEQUENTIAL) return false;
    std::string body;
    std::vector<uint32_t> dsts;
    if (!decompile_bytecode_proc_body(bp.compiled_body, num_nets, netlist, false, "nets", body, dsts)) {
        return false;
    }
    out << "extern \"C\" void eval_native_proc_" << id << "(uint64_t* __restrict nets) {\n";
    out << body;
    out << "}\n\n";
    return true;
}

static bool decompile_seq_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                               const std::vector<Net>* netlist, std::ostream& out,
                               std::vector<uint32_t>& out_dst_nets) {
    std::string body;
    if (!decompile_bytecode_proc_body(bp.compiled_body, num_nets, netlist, true, "cur", body, out_dst_nets)) {
        return false;
    }
    std::sort(out_dst_nets.begin(), out_dst_nets.end());
    out_dst_nets.erase(std::unique(out_dst_nets.begin(), out_dst_nets.end()), out_dst_nets.end());
    out << "extern \"C\" void eval_native_seq_proc_" << id
        << "(const uint64_t* __restrict cur, uint64_t* __restrict next, uint8_t* __restrict modified_mask) {\n";
    out << body;
    out << "}\n\n";
    return true;
}

struct NativeFlopUpdate {
    uint32_t pid = UINT32_MAX;
    uint32_t dst_net_id = UINT32_MAX;
    uint32_t width = 0;
    bool is_signed = false;

    bool has_reset = false;
    std::string rst_expr;
    uint64_t rst_val = 0;

    bool has_enable = false;
    std::string en_expr;

    std::string rhs_expr;
};

struct SimpleAssign {
    uint32_t dst_net_id = UINT32_MAX;
    ExpressionNode* rhs = nullptr;
};

static bool flatten_assign_stmts(const std::vector<std::unique_ptr<StatementNode>>& stmts,
                                 const std::string& scope,
                                 Engine& engine,
                                 std::vector<SimpleAssign>& out_assigns) {
    if (stmts.empty()) return false;
    for (const auto& s_ptr : stmts) {
        StatementNode* s = s_ptr.get();
        if (!s) return false;
        if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
            if (!flatten_assign_stmts(blk->statements, scope, engine, out_assigns)) return false;
            continue;
        }
        if (auto nba = dynamic_cast<NonBlockingAssignNode*>(s)) {
            if (nba->bit_idx || nba->bit_lsb || nba->stream_lhs || nba->intra_delay > 0 || nba->has_intra_event) {
                return false;
            }
            uint32_t dst = nba->cached_net_id;
            if (dst == UINT32_MAX) {
                size_t resolved = engine.get_net_id(scope, nba->target);
                if (resolved == (size_t)-1) return false;
                dst = (uint32_t)resolved;
            }
            if (dst >= engine.get_netlist().size() || engine.get_netlist()[dst].width > 64) return false;
            out_assigns.push_back({dst, nba->rhs.get()});
            continue;
        }
        if (dynamic_cast<BlockingAssignNode*>(s)) {
            return false;
        }
        return false;
    }
    return !out_assigns.empty();
}

static bool extract_signal_condition(ExpressionNode* cond,
                                     const std::string& scope,
                                     Engine& engine,
                                     uint32_t& out_net_id,
                                     bool& out_active_low) {
    if (!cond) return false;
    if (auto u = dynamic_cast<UnaryOpNode*>(cond)) {
        if (u->op == "!" || u->op == "~") {
            if (auto id = dynamic_cast<IdentifierNode*>(u->operand.get())) {
                uint32_t nid = id->cached_net_id;
                if (nid == UINT32_MAX) {
                    size_t res = engine.get_net_id(scope, id->name);
                    if (res == (size_t)-1) return false;
                    nid = (uint32_t)res;
                }
                if (nid >= engine.get_netlist().size()) return false;
                out_net_id = nid;
                out_active_low = true;
                return true;
            }
        }
    }
    if (auto b = dynamic_cast<BinaryOpNode*>(cond)) {
        if (b->op == "==" || b->op == "===") {
            IdentifierNode* id = dynamic_cast<IdentifierNode*>(b->lhs.get());
            ExpressionNode* const_side = b->rhs.get();
            if (!id) {
                id = dynamic_cast<IdentifierNode*>(b->rhs.get());
                const_side = b->lhs.get();
            }
            if (id && const_side) {
                LogicVal cv = engine.get_evaluator().eval_expr(const_side, scope);
                if (cv.get_raw_u64() == 0) {
                    uint32_t nid = id->cached_net_id;
                    if (nid == UINT32_MAX) {
                        size_t res = engine.get_net_id(scope, id->name);
                        if (res == (size_t)-1) return false;
                        nid = (uint32_t)res;
                    }
                    if (nid >= engine.get_netlist().size()) return false;
                    out_net_id = nid;
                    out_active_low = true;
                    return true;
                }
            }
        } else if (b->op == "!=" || b->op == "!==") {
            IdentifierNode* id = dynamic_cast<IdentifierNode*>(b->lhs.get());
            ExpressionNode* const_side = b->rhs.get();
            if (!id) {
                id = dynamic_cast<IdentifierNode*>(b->rhs.get());
                const_side = b->lhs.get();
            }
            if (id && const_side) {
                LogicVal cv = engine.get_evaluator().eval_expr(const_side, scope);
                if (cv.get_raw_u64() == 0) {
                    uint32_t nid = id->cached_net_id;
                    if (nid == UINT32_MAX) {
                        size_t res = engine.get_net_id(scope, id->name);
                        if (res == (size_t)-1) return false;
                        nid = (uint32_t)res;
                    }
                    if (nid >= engine.get_netlist().size()) return false;
                    out_net_id = nid;
                    out_active_low = false;
                    return true;
                }
            }
        }
    }
    if (auto id = dynamic_cast<IdentifierNode*>(cond)) {
        uint32_t nid = id->cached_net_id;
        if (nid == UINT32_MAX) {
            size_t res = engine.get_net_id(scope, id->name);
            if (res == (size_t)-1) return false;
            nid = (uint32_t)res;
        }
        if (nid >= engine.get_netlist().size()) return false;
        out_net_id = nid;
        out_active_low = false;
        return true;
    }
    return false;
}

static bool decompile_bytecode_helper(const CompiledExpr& compiled, size_t num_nets,
                                     const std::vector<Net>* netlist, std::string& out_code,
                                     const std::string& net_arr_name) {
    if (!compiled.is_compiled || !compiled.is_pure_2state_64) return false;
    std::vector<StackElem> stack;
    for (const auto& inst : compiled.instructions) {
        if (inst.op == Opcode::DONE) break;
        if (!eval_expr_opcode(inst, stack, num_nets, netlist, net_arr_name)) return false;
    }
    if (stack.size() != 1) return false;
    out_code = stack.back().expr;
    return true;
}

static bool get_rhs_cpp_expr(ExpressionNode* rhs_node,
                             uint32_t target_w,
                             bool target_signed,
                             const std::string& scope,
                             Engine& engine,
                             std::string& out_expr) {
    if (!rhs_node) return false;
    if (auto id = dynamic_cast<IdentifierNode*>(rhs_node)) {
        uint32_t src = id->cached_net_id;
        if (src == UINT32_MAX) {
            size_t res = engine.get_net_id(scope, id->name);
            if (res == (size_t)-1) return false;
            src = (uint32_t)res;
        }
        if (src >= engine.get_netlist().size()) return false;
        const auto& src_net = engine.get_netlist()[src];
        if (src_net.width > 64) return false;
        std::string cur_str = "cur[" + std::to_string(src) + "]";
        if (target_signed && src_net.width < target_w && src_net.width > 0) {
            cur_str = "cas_sign_extend64(" + cur_str + ", " + std::to_string(src_net.width) + ", " + std::to_string(target_w) + ")";
        }
        out_expr = cur_str;
        return true;
    }
    CompiledExpr comp = BytecodeCompiler::compile(rhs_node, scope, engine, target_w, target_signed);
    if (comp.is_compiled && comp.is_pure_2state_64) {
        return decompile_bytecode_helper(comp, engine.get_netlist().size(), &engine.get_netlist(), out_expr, "cur");
    }
    return false;
}

static bool try_extract_sequential_flop(const BoundProcess& bp,
                                        Engine& engine,
                                        std::vector<NativeFlopUpdate>& out_updates) {
    if (!bp.proc || bp.proc->body.empty()) return false;

    // Case 1: bp.is_pure_fast_proc (e.g. prim_flop_no_rst or simple transfers)
    if (bp.is_pure_fast_proc && !bp.fast_assignments.empty()) {
        for (const auto& fa : bp.fast_assignments) {
            uint32_t dst = fa.dst_net_id;
            uint32_t src = fa.src_net_id;
            if (dst >= engine.get_netlist().size() || src >= engine.get_netlist().size()) return false;
            const auto& dst_net = engine.get_netlist()[dst];
            const auto& src_net = engine.get_netlist()[src];
            if (dst_net.width > 64 || src_net.width > 64) return false;
            NativeFlopUpdate u;
            u.dst_net_id = dst;
            u.width = dst_net.width;
            u.is_signed = dst_net.is_signed;
            std::string cur_str = "cur[" + std::to_string(src) + "]";
            if (dst_net.is_signed && src_net.width < dst_net.width && src_net.width > 0) {
                cur_str = "cas_sign_extend64(" + cur_str + ", " + std::to_string(src_net.width) + ", " + std::to_string(dst_net.width) + ")";
            }
            u.rhs_expr = cur_str;
            out_updates.push_back(u);
        }
        return true;
    }

    // Case 2: Unpack top-level statement
    const StatementNode* top_stmt = bp.proc->body[0].get();
    if (bp.proc->body.size() == 1) {
        if (auto blk = dynamic_cast<const BlockStatementNode*>(top_stmt)) {
            if (blk->statements.size() == 1) {
                top_stmt = blk->statements[0].get();
            }
        }
    }

    auto if_stmt = dynamic_cast<const IfStatementNode*>(top_stmt);
    if (if_stmt) {
        std::string rst_expr;
        uint32_t rst_net_id = UINT32_MAX;
        bool rst_active_low = true;
        if (extract_signal_condition(if_stmt->condition.get(), bp.scope, engine, rst_net_id, rst_active_low)) {
            std::string rst_cond = "(cur[" + std::to_string(rst_net_id) + "] & 1ULL)";
            rst_expr = rst_active_low ? ("!(" + rst_cond + ")") : rst_cond;
        } else {
            CompiledExpr comp = BytecodeCompiler::compile(if_stmt->condition.get(), bp.scope, engine, 1, false);
            if (comp.is_compiled && comp.is_pure_2state_64) {
                std::string decomp;
                if (decompile_bytecode_helper(comp, engine.get_netlist().size(), &engine.get_netlist(), decomp, "cur")) {
                    rst_expr = "((" + decomp + ") != 0ULL)";
                } else {
                    return false;
                }
            } else {
                return false;
            }
        }

        std::vector<SimpleAssign> then_assigns;
        if (!flatten_assign_stmts(if_stmt->then_branch, bp.scope, engine, then_assigns)) {
            return false;
        }
        std::unordered_map<uint32_t, uint64_t> reset_vals;
        for (const auto& ta : then_assigns) {
            LogicVal lv = engine.get_evaluator().eval_expr(ta.rhs, bp.scope);
            reset_vals[ta.dst_net_id] = lv.get_raw_u64();
        }

        if (if_stmt->else_branch.empty()) return false;

        bool has_en = false;
        std::string en_expr;
        std::vector<SimpleAssign> else_assigns;

        const StatementNode* else_top = nullptr;
        if (if_stmt->else_branch.size() == 1) {
            else_top = if_stmt->else_branch[0].get();
            if (auto blk = dynamic_cast<const BlockStatementNode*>(else_top)) {
                if (blk->statements.size() == 1) {
                    else_top = blk->statements[0].get();
                }
            }
        }

        if (auto en_if = dynamic_cast<const IfStatementNode*>(else_top)) {
            if (!en_if->else_branch.empty()) {
                return false;
            }
            uint32_t en_net_id = UINT32_MAX;
            bool en_active_low = false;
            if (extract_signal_condition(en_if->condition.get(), bp.scope, engine, en_net_id, en_active_low)) {
                has_en = true;
                std::string en_cond = "(cur[" + std::to_string(en_net_id) + "] & 1ULL)";
                en_expr = en_active_low ? ("!(" + en_cond + ")") : en_cond;
            } else {
                CompiledExpr comp = BytecodeCompiler::compile(en_if->condition.get(), bp.scope, engine, 1, false);
                if (comp.is_compiled && comp.is_pure_2state_64) {
                    std::string decomp;
                    if (decompile_bytecode_helper(comp, engine.get_netlist().size(), &engine.get_netlist(), decomp, "cur")) {
                        has_en = true;
                        en_expr = "((" + decomp + ") != 0ULL)";
                    }
                }
            }
            if (has_en) {
                if (!flatten_assign_stmts(en_if->then_branch, bp.scope, engine, else_assigns)) {
                    return false;
                }
            } else {
                return false;
            }
        } else {
            if (!flatten_assign_stmts(if_stmt->else_branch, bp.scope, engine, else_assigns)) {
                return false;
            }
        }

        for (const auto& ea : else_assigns) {
            uint32_t dst = ea.dst_net_id;
            const auto& dst_net = engine.get_netlist()[dst];
            std::string rhs_code;
            if (!get_rhs_cpp_expr(ea.rhs, dst_net.width, dst_net.is_signed, bp.scope, engine, rhs_code)) {
                return false;
            }
            NativeFlopUpdate u;
            u.dst_net_id = dst;
            u.width = dst_net.width;
            u.is_signed = dst_net.is_signed;
            u.has_reset = true;
            u.rst_expr = rst_expr;
            u.rst_val = reset_vals.count(dst) ? reset_vals[dst] : 0ULL;
            u.has_enable = has_en;
            u.en_expr = en_expr;
            u.rhs_expr = rhs_code;
            out_updates.push_back(u);
        }
        return !out_updates.empty();
    }

    // Case 3: Direct statement list without if
    std::vector<SimpleAssign> direct_assigns;
    if (flatten_assign_stmts(bp.proc->body, bp.scope, engine, direct_assigns)) {
        for (const auto& da : direct_assigns) {
            uint32_t dst = da.dst_net_id;
            const auto& dst_net = engine.get_netlist()[dst];
            std::string rhs_code;
            if (!get_rhs_cpp_expr(da.rhs, dst_net.width, dst_net.is_signed, bp.scope, engine, rhs_code)) {
                return false;
            }
            NativeFlopUpdate u;
            u.dst_net_id = dst;
            u.width = dst_net.width;
            u.is_signed = dst_net.is_signed;
            u.rhs_expr = rhs_code;
            out_updates.push_back(u);
        }
        return !out_updates.empty();
    }

    return false;
}

static void emit_flop_update(const NativeFlopUpdate& f, std::ostream& out) {
    uint32_t dst = f.dst_net_id;
    uint32_t w = f.width;
    std::string mask = mask_u64_str(w);

    out << "  {\n";
    out << "    uint64_t val;\n";
    if (f.has_reset) {
        out << "    if (" << f.rst_expr << ") {\n";
        std::ostringstream rst_oss;
        rst_oss << "0x" << std::hex << std::uppercase << f.rst_val << "ULL";
        out << "      val = " << rst_oss.str() << ";\n";
        out << "    } else {\n";
        if (f.has_enable) {
            out << "      if (" << f.en_expr << ") {\n";
            out << "        val = (" << f.rhs_expr << ") & " << mask << ";\n";
            out << "      } else {\n";
            out << "        val = cur[" << dst << "];\n";
            out << "      }\n";
        } else {
            out << "      val = (" << f.rhs_expr << ") & " << mask << ";\n";
        }
        out << "    }\n";
    } else if (f.has_enable) {
        out << "    if (" << f.en_expr << ") {\n";
        out << "      val = (" << f.rhs_expr << ") & " << mask << ";\n";
        out << "    } else {\n";
        out << "      val = cur[" << dst << "];\n";
        out << "    }\n";
    } else {
        out << "    val = (" << f.rhs_expr << ") & " << mask << ";\n";
    }
    out << "    next[" << dst << "] = val;\n";
    out << "    if (val != cur[" << dst << "]) modified_mask[" << dst << "] = 1;\n";
    out << "  }\n";
}

} // anonymous namespace

bool NativeCodeGen::generate_comb_source(
    const std::string& output_cpp_path,
    const std::vector<ResolvedContinuousAssign>& rcas,
    std::vector<BoundProcess>& procs,
    Engine& engine
) {
    size_t num_nets = engine.get_netlist().size();
    const std::vector<Net>* netlist = &engine.get_netlist();

    // 1. Identify primary design clock
    std::unordered_map<size_t, size_t> clk_counts;
    for (const auto& bp : procs) {
        if (!bp.proc || bp.proc->type != ProcessType::SEQUENTIAL) continue;
        for (const auto& sens : bp.proc->sensitivity_list) {
            if (sens.edge == EdgeType::POSEDGE) {
                size_t nid = sens.net_id;
                if (nid == (size_t)-1) {
                    nid = engine.get_net_id(bp.scope, sens.signal_name);
                }
                if (nid < engine.get_netlist().size()) {
                    size_t canon = (nid < engine.get_canonical_net_map().size()) ? engine.get_canonical_net_map()[nid] : nid;
                    clk_counts[canon]++;
                }
            }
        }
    }

    size_t primary_clk_id = (size_t)-1;
    size_t max_clk_count = 0;
    for (const auto& kv : clk_counts) {
        if (kv.second > max_clk_count) {
            max_clk_count = kv.second;
            primary_clk_id = kv.first;
        }
    }

    std::vector<NativeFlopUpdate> all_seq_updates;
    std::vector<size_t> seq_proc_ids;
    std::vector<size_t> seq_4s_proc_ids;
    std::vector<size_t> seq_wide_proc_ids;
    std::ostringstream seq_proc_defs;
    std::ostringstream seq_ext_proc_defs;
    std::unordered_set<uint32_t> claimed_dst_nets;
    std::unordered_set<uint32_t> claimed_slice_nets;
    size_t seq_skip_clk = 0, seq_skip_not_2s = 0, seq_skip_mem = 0, seq_skip_decomp = 0, seq_skip_conflict = 0, seq_skip_uncomp = 0;
    if (primary_clk_id != (size_t)-1) {
        for (size_t i = 0; i < procs.size(); ++i) {
            auto& bp = procs[i];
            if (!bp.proc || bp.proc->type != ProcessType::SEQUENTIAL) continue;

            bool has_primary_clk = false;
            bool other_sens_ok = true;
            for (const auto& sens : bp.proc->sensitivity_list) {
                size_t nid = sens.net_id;
                if (nid == (size_t)-1) {
                    nid = engine.get_net_id(bp.scope, sens.signal_name);
                }
                size_t canon = (nid < engine.get_canonical_net_map().size()) ? engine.get_canonical_net_map()[nid] : nid;
                if (sens.edge == EdgeType::POSEDGE &&
                    (canon == primary_clk_id || sens.signal_name == "clk_i" || sens.signal_name == "clk" || sens.signal_name == "clk_sys")) {
                    has_primary_clk = true;
                } else if (sens.edge == EdgeType::NEGEDGE || sens.edge == EdgeType::POSEDGE) {
                    // Allowed async reset edge
                } else {
                    other_sens_ok = false;
                }
            }

            if (!has_primary_clk || !other_sens_ok) { seq_skip_clk++; continue; }

            std::vector<NativeFlopUpdate> updates;
            if (try_extract_sequential_flop(bp, engine, updates)) {
                bool conflict = false;
                for (const auto& u : updates) {
                    if (claimed_dst_nets.count(u.dst_net_id) || claimed_slice_nets.count(u.dst_net_id)) {
                        conflict = true;
                        break;
                    }
                }
                if (!conflict) {
                    bp.is_native_seq = true;
                    for (auto& u : updates) {
                        u.pid = static_cast<uint32_t>(i);
                        claimed_dst_nets.insert(u.dst_net_id);
                        bp.comb_target_nets.push_back(u.dst_net_id);
                        all_seq_updates.push_back(std::move(u));
                    }
                } else {
                    seq_skip_conflict++;
                }
            } else if (!std::getenv("CAS_NO_SEQ_PROC") && bp.is_bytecode_compiled && bp.compiled_body.is_pure_2state_64 && bp.compiled_body.mem_table.empty()) {
                std::ostringstream tmp_def;
                std::vector<uint32_t> dsts;
                if (decompile_seq_proc(bp, i, num_nets, netlist, tmp_def, dsts)) {
                    bool conflict = false;
                    for (uint32_t d : dsts) {
                        if (claimed_dst_nets.count(d) || claimed_slice_nets.count(d)) {
                            conflict = true;
                            break;
                        }
                    }
                    if (!conflict && !dsts.empty()) {
                        bp.is_native_seq = true;
                        for (uint32_t d : dsts) {
                            claimed_dst_nets.insert(d);
                            bp.comb_target_nets.push_back(d);
                        }
                        seq_proc_defs << tmp_def.str();
                        seq_proc_ids.push_back(i);
                    } else {
                        seq_skip_conflict++;
                    }
                } else {
                    seq_skip_decomp++;
                }
            } else if (!std::getenv("CAS_NO_SEQ_PROC") && bp.is_bytecode_compiled && !bp.compiled_body.is_pure_2state_64 && bp.compiled_body.mem_table.empty()) {
                std::ostringstream tmp_def;
                std::vector<uint32_t> dsts;
                bool is_wide = false;
                bool has_whole = true;
                bool ok = cas_codegen_ext::decompile_4s_seq_proc(bp, i, num_nets, netlist, tmp_def, dsts, &has_whole);
                if (!ok) {
                    tmp_def.str(""); tmp_def.clear(); dsts.clear(); has_whole = true;
                    ok = cas_codegen_ext::decompile_wide_seq_proc(bp, i, num_nets, netlist, tmp_def, dsts, &has_whole);
                    is_wide = ok;
                }
                if (ok) {
                    bool conflict = false;
                    for (uint32_t d : dsts) {
                        if (claimed_dst_nets.count(d) || (has_whole && claimed_slice_nets.count(d))) { conflict = true; break; }
                    }
                    if (!conflict && !dsts.empty()) {
                        bp.is_native_seq_ext = true;
                        for (uint32_t d : dsts) {
                            if (has_whole) claimed_dst_nets.insert(d);
                            else claimed_slice_nets.insert(d);
                            bp.comb_target_nets.push_back(d);
                        }
                        seq_ext_proc_defs << tmp_def.str();
                        if (is_wide) seq_wide_proc_ids.push_back(i);
                        else seq_4s_proc_ids.push_back(i);
                    } else {
                        seq_skip_conflict++;
                    }
                } else {
                    seq_skip_not_2s++;
                }
            } else {
                if (!bp.is_bytecode_compiled) seq_skip_uncomp++;
                else if (!bp.compiled_body.is_pure_2state_64) seq_skip_not_2s++;
                else if (!bp.compiled_body.mem_table.empty()) seq_skip_mem++;
            }
        }
    }
    if (std::getenv("CAS_AUDIT_REMAINING")) {
        std::cout << "[AUDIT_SEQ_NATIVE_SKIP] clk=" << seq_skip_clk
                  << " uncomp=" << seq_skip_uncomp
                  << " not_2s=" << seq_skip_not_2s
                  << " mem=" << seq_skip_mem
                  << " decomp=" << seq_skip_decomp
                  << " conflict=" << seq_skip_conflict << "\n";
    }

    std::ofstream out(output_cpp_path);
    if (!out.is_open()) return false;

    out << "// Auto-generated by CAS NativeCodeGen (Sprint J: AVX2 Accelerated)\n";
    out << "#include <cstdint>\n";
    out << "#include <cstddef>\n";
    out << "#include <stdbool.h>\n";
    out << "#if defined(__AVX2__)\n";
    out << "#include <immintrin.h>\n";
    out << "#endif\n\n";
    out << "typedef void (*NativeEvalFn)(uint64_t* __restrict);\n";
    out << "typedef void (*NativeSeqEvalFn)(const uint64_t* __restrict, uint64_t* __restrict, uint8_t* __restrict);\n";
    cas_codegen_ext::emit_ext_helpers(out);
    AstNativeCodeGen::emit_ast_runtime_header(out);
    engine.scheduler.native_dispatch.ast_exprs.clear();
    engine.scheduler.native_dispatch.ast_stmts.clear();
    engine.scheduler.native_dispatch.ast_scopes.clear();
    engine.scheduler.native_dispatch.ast_mems.clear();
    engine.scheduler.native_dispatch.ast_mem_names.clear();

    out << "static inline uint64_t cas_sign_extend64(uint64_t val, uint32_t from_w, uint32_t to_w) {\n";
    out << "    if (from_w >= to_w || from_w == 0 || from_w >= 64) return val;\n";
    out << "    if ((val >> (from_w - 1)) & 1ULL) {\n";
    out << "        uint64_t sign_ext = (~0ULL) << from_w;\n";
    out << "        uint64_t mask = (to_w >= 64) ? ~0ULL : ((1ULL << to_w) - 1ULL);\n";
    out << "        return (val | sign_ext) & mask;\n";
    out << "    }\n";
    out << "    return val;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_sra64(uint64_t a, uint32_t w, uint64_t b, bool is_signed) {\n";
    out << "    if (!is_signed) return (b >= w) ? 0ULL : (a >> b);\n";
    out << "    if (w == 0) return 0ULL;\n";
    out << "    bool sign_bit = (a >> (w - 1)) & 1ULL;\n";
    out << "    if (b >= w) {\n";
    out << "        return sign_bit ? ((w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL)) : 0ULL;\n";
    out << "    }\n";
    out << "    uint64_t res = a >> b;\n";
    if (netlist) {
        out << "    if (sign_bit) {\n";
        out << "        uint64_t fill_mask = (~0ULL) << (w - b);\n";
        out << "        uint64_t width_mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
        out << "        res |= (fill_mask & width_mask);\n";
        out << "    }\n";
    }
    out << "    return res;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_parity64(uint64_t v) {\n";
    out << "    return static_cast<uint64_t>(__builtin_parityll(v));\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_replicate64(uint64_t v, uint32_t uw, uint32_t cnt) {\n";
    out << "    if (uw == 0 || cnt == 0) return 0ULL;\n";
    out << "    uint64_t umask = (uw >= 64U) ? ~0ULL : ((1ULL << uw) - 1ULL);\n";
    out << "    uint64_t unit = v & umask;\n";
    out << "    uint64_t res = 0ULL;\n";
    out << "    for (uint32_t i = 0; i < cnt; ++i) res = (res << uw) | unit;\n";
    out << "    return res;\n";
    out << "}\n\n";

    out << "static inline bool cas_dyn_slice_lsb(uint64_t idx_val, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64, int64_t& out_lsb) {\n";
    out << "    int64_t idx = (int64_t)idx_val;\n";
    out << "    if ((flags & 8U) && idx_w > 0 && idx_w < 64U) {\n";
    out << "        uint64_t m = (1ULL << idx_w) - 1ULL;\n";
    out << "        uint64_t v = idx_val & m;\n";
    out << "        if ((v >> (idx_w - 1U)) & 1ULL) v |= (~0ULL << idx_w);\n";
    out << "        idx = (int64_t)v;\n";
    out << "    }\n";
    out << "    int32_t base_right = (int32_t)(uint32_t)(imm64 & 0xFFFFFFFFULL);\n";
    out << "    uint32_t elem_w = (uint32_t)(imm64 >> 32);\n";
    out << "    if (elem_w == 0U) elem_w = 1U;\n";
    out << "    if (flags & 2U) {\n";
    out << "        int64_t lsb = (flags & 1U) ? (idx - ((int64_t)sw - 1) - base_right) : (idx - base_right);\n";
    out << "        if (lsb < 0) return false;\n";
    out << "        out_lsb = lsb;\n";
    out << "        return true;\n";
    out << "    }\n";
    out << "    int64_t rel = (flags & 4U) ? ((int64_t)base_right - idx) : (idx - (int64_t)base_right);\n";
    out << "    if (rel < 0) return false;\n";
    out << "    out_lsb = rel * (int64_t)elem_w;\n";
    out << "    return true;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_extract_dyn_slice64(uint64_t v, uint32_t vw, uint64_t idx_val, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64) {\n";
    out << "    int64_t lsb = 0;\n";
    out << "    if (!cas_dyn_slice_lsb(idx_val, idx_w, sw, flags, imm64, lsb)) return 0ULL;\n";
    out << "    if (lsb >= 64 || (uint64_t)lsb >= vw) return 0ULL;\n";
    out << "    uint64_t mask = (sw >= 64U) ? ~0ULL : ((1ULL << sw) - 1ULL);\n";
    out << "    return (v >> lsb) & mask;\n";
    out << "}\n\n";

    std::vector<std::string> rca_fn_ptrs(rcas.size(), "nullptr");
    std::vector<std::string> rca_4s_ptrs(rcas.size(), "nullptr");
    std::vector<std::string> rca_wide_ptrs(rcas.size(), "nullptr");
    std::vector<std::string> ast_rca_ptrs(rcas.size(), "nullptr");
    std::vector<uint8_t> ast_topo_eligible(rcas.size(), 0);
    std::vector<std::string> ast_topo_bodies(rcas.size());
    std::unordered_map<uint32_t, std::vector<uint32_t>> ast_topo_srcs;
    for (size_t i = 0; i < rcas.size(); ++i) {
        if (decompile_rca(rcas[i], i, num_nets, netlist, &engine, out)) {
            rca_fn_ptrs[i] = "&eval_native_rca_" + std::to_string(i);
        } else if (cas_codegen_ext::decompile_4s_rca(rcas[i], i, num_nets, netlist, out)) {
            rca_4s_ptrs[i] = "&eval_native_4s_rca_" + std::to_string(i);
        } else if (cas_codegen_ext::decompile_wide_rca(rcas[i], i, num_nets, netlist, out)) {
            rca_wide_ptrs[i] = "&eval_native_wide_rca_" + std::to_string(i);
        } else {
            bool topo_ok = false;
            std::vector<uint32_t> read_nids;
            std::string topo_body;
            if (AstNativeCodeGen::decompile_ast_rca(rcas[i], i, engine,
                                                    engine.scheduler.native_dispatch.ast_exprs,
                                                    engine.scheduler.native_dispatch.ast_scopes, out,
                                                    &topo_ok, &read_nids, &topo_body)) {
                ast_rca_ptrs[i] = "&eval_native_ast_rca_" + std::to_string(i);
                if (topo_ok) {
                    ast_topo_eligible[i] = 1;
                    ast_topo_bodies[i] = std::move(topo_body);
                    std::sort(read_nids.begin(), read_nids.end());
                    read_nids.erase(std::unique(read_nids.begin(), read_nids.end()), read_nids.end());
                    ast_topo_srcs[static_cast<uint32_t>(i)] = std::move(read_nids);
                }
            }
        }
    }

    std::vector<std::string> proc_fn_ptrs(procs.size(), "nullptr");
    std::vector<std::string> proc_4s_ptrs(procs.size(), "nullptr");
    std::vector<std::string> proc_wide_ptrs(procs.size(), "nullptr");
    std::vector<std::string> ast_proc_ptrs(procs.size(), "nullptr");
    std::vector<uint8_t> ast_proc_uses_ctx(procs.size(), 1);
    std::vector<bool> ast_proc_fp_eligible(procs.size(), false);
    std::vector<uint8_t> ast_proc_fp_uses_leaf(procs.size(), 0);
    std::vector<std::vector<uint32_t>> ast_proc_read_nids(procs.size());
    std::vector<std::vector<uint32_t>> ast_proc_write_nids(procs.size());
    for (size_t i = 0; i < procs.size(); ++i) {
        if (decompile_proc(procs[i], i, num_nets, netlist, out)) {
            proc_fn_ptrs[i] = "&eval_native_proc_" + std::to_string(i);
        } else if (cas_codegen_ext::decompile_4s_proc(procs[i], i, num_nets, netlist, out)) {
            proc_4s_ptrs[i] = "&eval_native_4s_proc_" + std::to_string(i);
        } else if (cas_codegen_ext::decompile_wide_proc(procs[i], i, num_nets, netlist, out)) {
            proc_wide_ptrs[i] = "&eval_native_wide_proc_" + std::to_string(i);
        } else {
            bool fp_ok = false;
            bool fp_uses_leaf = false;
            size_t ex_before = engine.scheduler.native_dispatch.ast_exprs.size();
            size_t st_before = engine.scheduler.native_dispatch.ast_stmts.size();
            if (AstNativeCodeGen::decompile_ast_proc(procs[i], i, engine,
                                                     engine.scheduler.native_dispatch.ast_exprs,
                                                     engine.scheduler.native_dispatch.ast_stmts,
                                                     engine.scheduler.native_dispatch.ast_scopes, out,
                                                     &fp_ok, &ast_proc_read_nids[i], &ast_proc_write_nids[i],
                                                     &fp_uses_leaf)) {
                ast_proc_ptrs[i] = "&eval_native_ast_proc_" + std::to_string(i);
                ast_proc_fp_eligible[i] = fp_ok;
                ast_proc_fp_uses_leaf[i] = fp_uses_leaf ? 1 : 0;
                ast_proc_uses_ctx[i] = (engine.scheduler.native_dispatch.ast_exprs.size() > ex_before) ? 1 : 0;
            }
        }
    }

    if (std::getenv("CAS_AUDIT_AST_CODEGEN")) {
        std::unordered_map<std::string, size_t> leaf_expr_counts, exec_stmt_counts, uncomp_rca_counts;
        for (void* ep : engine.scheduler.native_dispatch.ast_exprs) {
            auto* e = static_cast<ExpressionNode*>(ep);
            leaf_expr_counts[e ? typeid(*e).name() : "null"]++;
        }
        for (void* sp : engine.scheduler.native_dispatch.ast_stmts) {
            auto* s = static_cast<StatementNode*>(sp);
            exec_stmt_counts[s ? typeid(*s).name() : "null"]++;
        }
        size_t uncomp_rcas = 0;
        for (size_t i = 0; i < rcas.size(); ++i) {
            if (rca_fn_ptrs[i] == "nullptr" && rca_4s_ptrs[i] == "nullptr" &&
                rca_wide_ptrs[i] == "nullptr" && ast_rca_ptrs[i] == "nullptr") {
                uncomp_rcas++;
                std::string k = "other";
                if (rcas[i].drivers.empty()) k = "empty_drivers";
                else if (rcas[i].drivers.size() > 1) k = "multi_driver";
                else if (rcas[i].drivers[0].is_gate) k = "gate";
                else if (!rcas[i].drivers[0].rhs) k = "null_rhs";
                else {
                    const auto& tn = engine.netlist[rcas[i].target.net_id];
                    if (rcas[i].target.offset != 0 || rcas[i].target.width != tn.width) k = std::string("slice:") + typeid(*rcas[i].drivers[0].rhs).name();
                    else if (tn.width > 64) k = std::string("wide:") + typeid(*rcas[i].drivers[0].rhs).name();
                    else k = typeid(*rcas[i].drivers[0].rhs).name();
                }
                uncomp_rca_counts[k]++;
            }
        }
        auto print_top = [](const char* label, const std::unordered_map<std::string, size_t>& m, size_t top_n) {
            std::vector<std::pair<std::string, size_t>> v(m.begin(), m.end());
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            std::cout << label << " (unique=" << v.size() << "):\n";
            for (size_t i = 0; i < std::min(top_n, v.size()); ++i) {
                std::cout << "  " << v[i].second << "  " << v[i].first << "\n";
            }
        };
        std::cout << "[AUDIT_AST_CODEGEN] ast_exprs(leaf_u64)=" << engine.scheduler.native_dispatch.ast_exprs.size()
                  << " ast_stmts(exec_stmt)=" << engine.scheduler.native_dispatch.ast_stmts.size()
                  << " uncomp_rcas=" << uncomp_rcas << "\n";
        print_top("[AUDIT_LEAF_U64_TOP]", leaf_expr_counts, 10);
        print_top("[AUDIT_EXEC_STMT_TOP]", exec_stmt_counts, 10);
        print_top("[AUDIT_UNCOMP_RCA_TOP]", uncomp_rca_counts, 10);
    }

    out << seq_proc_defs.str();

    out << "extern \"C\" void eval_clock_posedge_native(\n";
    out << "    const uint64_t* __restrict cur,\n";
    out << "    uint64_t* __restrict next,\n";
    out << "    uint8_t* __restrict modified_mask\n";
    out << ") {\n";
    for (const auto& u : all_seq_updates) {
        emit_flop_update(u, out);
    }
    for (size_t spid : seq_proc_ids) {
        out << "    eval_native_seq_proc_" << spid << "(cur, next, modified_mask);\n";
    }
    out << "}\n\n";

    out << "extern \"C\" void eval_clock_posedge_safe_native(\n";
    out << "    const uint64_t* __restrict cur,\n";
    out << "    uint64_t* __restrict next,\n";
    out << "    uint8_t* __restrict modified_mask,\n";
    out << "    const uint8_t* __restrict bval_mask,\n";
    out << "    uint8_t* __restrict proc_fired\n";
    out << ") {\n";
    {
        auto extract_cur_nids = [](const std::string& expr, std::vector<uint32_t>& dst) {
            size_t pos = 0;
            while ((pos = expr.find("cur[", pos)) != std::string::npos) {
                pos += 4;
                uint32_t v = 0;
                bool any = false;
                while (pos < expr.size() && expr[pos] >= '0' && expr[pos] <= '9') {
                    v = v * 10U + static_cast<uint32_t>(expr[pos] - '0');
                    pos++;
                    any = true;
                }
                if (any) dst.push_back(v);
            }
        };
        std::map<uint32_t, std::vector<const NativeFlopUpdate*>> by_pid;
        for (const auto& u : all_seq_updates) {
            by_pid[u.pid].push_back(&u);
        }
        for (const auto& kv : by_pid) {
            std::vector<uint32_t> srcs;
            for (const auto* u : kv.second) {
                extract_cur_nids(u->rst_expr, srcs);
                extract_cur_nids(u->en_expr, srcs);
                extract_cur_nids(u->rhs_expr, srcs);
            }
            std::sort(srcs.begin(), srcs.end());
            srcs.erase(std::unique(srcs.begin(), srcs.end()), srcs.end());
            if (!srcs.empty()) {
                out << "    if (!(";
                for (size_t si = 0; si < srcs.size(); ++si) {
                    if (si > 0) out << " | ";
                    out << "bval_mask[" << srcs[si] << "U]";
                }
                out << ")) {\n";
            }
            for (const auto* u : kv.second) emit_flop_update(*u, out);
            if (kv.first != UINT32_MAX) out << "        proc_fired[" << kv.first << "U] = 1;\n";
            if (!srcs.empty()) out << "    }\n";
        }
        for (size_t spid : seq_proc_ids) {
            std::vector<uint32_t> srcs;
            for (const auto& inst : procs[spid].compiled_body.instructions) {
                if (inst.op == Opcode::DONE) break;
                if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                    srcs.push_back(inst.arg0);
                }
            }
            std::sort(srcs.begin(), srcs.end());
            srcs.erase(std::unique(srcs.begin(), srcs.end()), srcs.end());
            if (!srcs.empty()) {
                out << "    if (!(";
                for (size_t si = 0; si < srcs.size(); ++si) {
                    if (si > 0) out << " | ";
                    out << "bval_mask[" << srcs[si] << "U]";
                }
                out << ")) {\n";
            }
            out << "        eval_native_seq_proc_" << spid << "(cur, next, modified_mask);\n";
            out << "        proc_fired[" << spid << "U] = 1;\n";
            if (!srcs.empty()) out << "    }\n";
        }
    }
    out << "}\n\n";

    out << seq_ext_proc_defs.str();
    out << "extern \"C\" void eval_clock_posedge_ext_native(\n";
    out << "    const uint64_t* __restrict nets_a, const uint64_t* __restrict nets_b,\n";
    out << "    uint64_t* __restrict next_a, uint64_t* __restrict next_b,\n";
    out << "    const uint64_t* __restrict wide_a, const uint64_t* __restrict wide_b,\n";
    out << "    uint64_t* __restrict next_wide_a, uint64_t* __restrict next_wide_b,\n";
    out << "    uint8_t* __restrict modified_mask\n";
    out << ") {\n";
    for (size_t spid : seq_4s_proc_ids) {
        out << "    eval_native_4s_seq_proc_" << spid << "(nets_a, nets_b, next_a, next_b, modified_mask);\n";
    }
    for (size_t spid : seq_wide_proc_ids) {
        out << "    eval_native_wide_seq_proc_" << spid << "(nets_a, nets_b, next_a, next_b, wide_a, wide_b, next_wide_a, next_wide_b, modified_mask);\n";
    }
    out << "}\n\n";

    std::vector<uint32_t> unified_topo_order;
    if (ast_topo_srcs.empty()) {
        unified_topo_order = engine.get_topological_order().topological_rca_order;
    } else {
        std::vector<uint32_t> cands;
        std::unordered_map<uint32_t, std::vector<uint32_t>> net_to_drv;
        const auto& cmap = engine.get_canonical_net_map();
        const auto& amem = engine.get_alias_members();
        for (size_t i = 0; i < rcas.size(); ++i) {
            bool is_comp = (rca_fn_ptrs[i] != "nullptr" && rcas[i].compiled_expr.is_compiled && rcas[i].compiled_expr.is_pure_2state_64 &&
                            rcas[i].target.width <= 64 && rcas[i].target.offset < 64 && (rcas[i].target.offset + rcas[i].target.width) <= 64);
            if (!is_comp && !ast_topo_eligible[i]) continue;
            uint32_t idx = static_cast<uint32_t>(i);
            cands.push_back(idx);
            uint32_t dst = (rcas[i].target.net_id < cmap.size()) ? static_cast<uint32_t>(cmap[rcas[i].target.net_id]) : rcas[i].target.net_id;
            net_to_drv[dst].push_back(idx);
            if (dst < amem.size()) {
                for (size_t oid : amem[dst]) {
                    if (oid != dst) net_to_drv[static_cast<uint32_t>(oid)].push_back(idx);
                }
            }
        }
        std::unordered_map<uint32_t, std::unordered_set<uint32_t>> adj;
        std::unordered_map<uint32_t, uint32_t> in_deg;
        std::unordered_set<uint32_t> self_cyc;
        for (uint32_t v : cands) in_deg[v] = 0;
        for (uint32_t v : cands) {
            std::unordered_set<uint32_t> rnets;
            if (ast_topo_eligible[v]) {
                for (uint32_t raw_id : ast_topo_srcs[v]) {
                    uint32_t cid = (raw_id < cmap.size()) ? static_cast<uint32_t>(cmap[raw_id]) : raw_id;
                    rnets.insert(cid);
                }
            } else {
                for (const auto& inst : rcas[v].compiled_expr.instructions) {
                    if (inst.op == Opcode::DONE) break;
                    if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                        uint32_t cid = (inst.arg0 < cmap.size()) ? static_cast<uint32_t>(cmap[inst.arg0]) : inst.arg0;
                        rnets.insert(cid);
                    }
                }
            }
            for (uint32_t snet : rnets) {
                auto it = net_to_drv.find(snet);
                if (it != net_to_drv.end()) {
                    for (uint32_t u : it->second) {
                        if (u != v) {
                            if (adj[u].insert(v).second) in_deg[v]++;
                        } else {
                            self_cyc.insert(v);
                        }
                    }
                }
            }
        }
        std::priority_queue<uint32_t, std::vector<uint32_t>, std::greater<uint32_t>> pq;
        for (uint32_t v : cands) {
            if (!self_cyc.count(v) && in_deg[v] == 0) pq.push(v);
        }
        unified_topo_order.reserve(cands.size());
        while (!pq.empty()) {
            uint32_t u = pq.top(); pq.pop();
            unified_topo_order.push_back(u);
            auto it = adj.find(u);
            if (it != adj.end()) {
                for (uint32_t v : it->second) {
                    if (--in_deg[v] == 0 && !self_cyc.count(v)) pq.push(v);
                }
            }
        }
    }

    const size_t topo_total = unified_topo_order.size();
    const size_t num_topo_chunks = topo_total == 0 ? 0 : std::min<size_t>(64, std::max<size_t>(1, (topo_total + 63) / 64));
    for (size_t c = 0; c < num_topo_chunks; ++c) {
        size_t start = (c * topo_total) / num_topo_chunks;
        size_t end = ((c + 1) * topo_total) / num_topo_chunks;
        out << "static void eval_topo_chunk_" << c << "(uint64_t* __restrict nets) {\n";
        for (size_t idx = start; idx < end; ++idx) {
            uint32_t rca_idx = unified_topo_order[idx];
            if (rca_idx < rcas.size()) {
                if (rca_fn_ptrs[rca_idx] != "nullptr") {
                    out << "    eval_native_rca_" << rca_idx << "(nets);\n";
                } else if (ast_topo_eligible[rca_idx]) {
                    out << ast_topo_bodies[rca_idx];
                }
            }
        }
        out << "}\n\n";
    }
    out << "extern \"C\" void eval_topological_comb_native(uint64_t* __restrict nets) {\n";
    for (size_t c = 0; c < num_topo_chunks; ++c) {
        out << "    eval_topo_chunk_" << c << "(nets);\n";
    }
    out << "}\n\n";

    out << "extern \"C\" const uint32_t cas_topo_rca_order[] = {\n    " << unified_topo_order.size() << "U";
    for (uint32_t rca_idx : unified_topo_order) {
        out << ", " << rca_idx << "U";
    }
    out << "\n};\n\n";

    out << "extern \"C\" const uint32_t cas_topo_ast_rca_meta[] = {\n    " << ast_topo_srcs.size() << "U";
    for (const auto& kv : ast_topo_srcs) {
        out << ", " << kv.first << "U, " << kv.second.size() << "U";
        for (uint32_t sid : kv.second) out << ", " << sid << "U";
    }
    out << "\n};\n\n";

    out << "extern \"C\" const uint32_t cas_wide_slot_arr[] = {\n    ";
    {
        uint32_t next_slot = 0;
        for (size_t i = 0; i < num_nets; ++i) {
            if (i > 0) out << ((i % 16 == 0) ? ",\n    " : ", ");
            if (netlist && i < netlist->size() && (*netlist)[i].width > 64 && (*netlist)[i].width <= 2048) {
                out << (next_slot++) << "U";
            } else {
                out << "0xFFFFFFFFU";
            }
        }
        if (num_nets == 0) out << "0xFFFFFFFFU";
    }
    out << "\n};\n\n";

    // Zero-Queue Dirty-Bitmask Combinational Fixed-Point Pass (eval_comb_fixpoint_native)
    std::vector<uint32_t> fixpoint_proc_ids;
    std::vector<uint32_t> fixpoint_targets;
    std::vector<uint32_t> fixpoint_srcs;
    std::vector<uint32_t> topo_targets;
    std::unordered_set<uint32_t> fp_target_set;
    std::unordered_set<uint32_t> fp_src_set;
    std::unordered_set<uint32_t> topo_src_set;
    std::unordered_map<uint32_t, uint64_t> topo_src_chunk_mask;
    std::vector<std::vector<uint32_t>> chunk_targets(num_topo_chunks);
    const auto& fp_cmap = engine.get_canonical_net_map();
    const auto& fp_amem = engine.get_alias_members();
    std::vector<uint32_t> topo_alias_targets;
    {
        std::unordered_set<uint32_t> seen_topo;
        for (size_t c = 0; c < num_topo_chunks; ++c) {
            size_t start = (c * unified_topo_order.size()) / num_topo_chunks;
            size_t end = ((c + 1) * unified_topo_order.size()) / num_topo_chunks;
            uint64_t cbit = (1ULL << c);
            std::unordered_set<uint32_t> seen_chunk_tgt;
            for (size_t pos = start; pos < end; ++pos) {
                uint32_t rca_idx = unified_topo_order[pos];
                if (rca_idx >= rcas.size()) continue;
                uint32_t nid = rcas[rca_idx].target.net_id;
                if (nid < num_nets && netlist && (*netlist)[nid].width > 0 && (*netlist)[nid].width <= 64 && !(*netlist)[nid].has_procedural_assign) {
                    if (fp_target_set.insert(nid).second) fixpoint_targets.push_back(nid);
                    if (seen_chunk_tgt.insert(nid).second) chunk_targets[c].push_back(nid);
                    if (seen_topo.insert(nid).second) {
                        topo_targets.push_back(nid);
                        uint32_t cid = (nid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[nid]) : nid;
                        if (cid != nid || (cid < fp_amem.size() && fp_amem[cid].size() > 1)) {
                            topo_alias_targets.push_back(nid);
                        }
                    }
                }
                if (ast_topo_eligible[rca_idx]) {
                    for (uint32_t raw_id : ast_topo_srcs[rca_idx]) {
                        uint32_t cid = (raw_id < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[raw_id]) : raw_id;
                        topo_src_set.insert(cid);
                        topo_src_chunk_mask[cid] |= cbit;
                    }
                } else {
                    for (const auto& inst : rcas[rca_idx].compiled_expr.instructions) {
                        if (inst.op == Opcode::DONE) break;
                        if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                            uint32_t cid = (inst.arg0 < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[inst.arg0]) : inst.arg0;
                            topo_src_set.insert(cid);
                            topo_src_chunk_mask[cid] |= cbit;
                        }
                    }
                }
            }
        }
    }
    std::unordered_map<uint32_t, std::vector<uint32_t>> net_to_fp_procs;
    std::vector<std::vector<uint32_t>> fp_proc_raw_srcs;
    std::vector<std::vector<uint32_t>> fp_proc_targets;
    std::vector<bool> fp_proc_is_ast;
    std::vector<bool> fp_proc_uses_leaf;
    std::unordered_map<uint32_t, std::vector<uint32_t>> ast_leaf_fanin;
    for (size_t i = 0; i < procs.size(); ++i) {
        if (ast_proc_fp_eligible[i] && ast_proc_fp_uses_leaf[i]) {
            ast_leaf_fanin[static_cast<uint32_t>(i)] = {};
        }
    }
    if (!ast_leaf_fanin.empty()) {
        for (size_t nid = 0; nid < engine.fanout.net_to_comb_proc.size(); ++nid) {
            for (uint32_t pid : engine.fanout.net_to_comb_proc[nid]) {
                auto it = ast_leaf_fanin.find(pid);
                if (it != ast_leaf_fanin.end()) it->second.push_back(static_cast<uint32_t>(nid));
            }
        }
    }
    for (size_t i = 0; i < procs.size(); ++i) {
        bool is_comp_fp = (proc_fn_ptrs[i] != "nullptr" && procs[i].compiled_body.is_compiled &&
                           procs[i].compiled_body.is_pure_2state_64 &&
                           !procs[i].comb_target_nets.empty() && procs[i].comb_target_nets.size() <= 32);
        bool is_ast_fp = ast_proc_fp_eligible[i] && !ast_proc_fp_uses_leaf[i];
        if (!is_comp_fp && !is_ast_fp) continue;

        const std::vector<uint32_t>& tlist = is_comp_fp ? procs[i].comb_target_nets : ast_proc_write_nids[i];
        if (is_comp_fp) {
            bool ok = true;
            for (uint32_t tid : tlist) {
                if (tid >= num_nets || !netlist || (*netlist)[tid].width == 0 || (*netlist)[tid].width > 64 || (*netlist)[tid].has_procedural_assign) {
                    ok = false; break;
                }
                if (!engine.module_path_delays.empty()) {
                    uint32_t cid = (tid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[tid]) : tid;
                    for (const auto& mpd : engine.module_path_delays) {
                        if (mpd.dst_net_id == cid) { ok = false; break; }
                    }
                    if (!ok) break;
                }
            }
            if (!ok) continue;
        }

        uint32_t fp_idx = static_cast<uint32_t>(fixpoint_proc_ids.size());
        fixpoint_proc_ids.push_back(static_cast<uint32_t>(i));
        fp_proc_is_ast.push_back(is_ast_fp);
        fp_proc_uses_leaf.push_back(is_ast_fp && ast_proc_fp_uses_leaf[i] != 0);
        fp_proc_targets.push_back(tlist);
        for (uint32_t tid : tlist) {
            if (fp_target_set.insert(tid).second) fixpoint_targets.push_back(tid);
        }
        std::vector<uint32_t> raw_srcs;
        std::unordered_set<uint32_t> seen_raw;
        std::unordered_set<uint32_t> seen_cid;
        if (is_comp_fp) {
            for (const auto& inst : procs[i].compiled_body.instructions) {
                if (inst.op == Opcode::DONE) break;
                if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                    if (seen_raw.insert(inst.arg0).second) raw_srcs.push_back(inst.arg0);
                    if (fp_src_set.insert(inst.arg0).second) fixpoint_srcs.push_back(inst.arg0);
                    uint32_t cid = (inst.arg0 < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[inst.arg0]) : inst.arg0;
                    if (seen_cid.insert(cid).second) {
                        net_to_fp_procs[cid].push_back(fp_idx);
                    }
                }
            }
        } else {
            for (uint32_t sid : ast_proc_read_nids[i]) {
                if (seen_raw.insert(sid).second) raw_srcs.push_back(sid);
                if (fp_src_set.insert(sid).second) fixpoint_srcs.push_back(sid);
                uint32_t cid = (sid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[sid]) : sid;
                if (seen_cid.insert(cid).second) {
                    net_to_fp_procs[cid].push_back(fp_idx);
                }
            }
            if (ast_proc_fp_uses_leaf[i]) {
                auto lit = ast_leaf_fanin.find(static_cast<uint32_t>(i));
                if (lit != ast_leaf_fanin.end()) {
                    for (uint32_t sid : lit->second) {
                        if (seen_raw.insert(sid).second) raw_srcs.push_back(sid);
                        if (fp_src_set.insert(sid).second) fixpoint_srcs.push_back(sid);
                        uint32_t cid = (sid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[sid]) : sid;
                        if (seen_cid.insert(cid).second) {
                            net_to_fp_procs[cid].push_back(fp_idx);
                        }
                    }
                }
            }
        }
        fp_proc_raw_srcs.push_back(std::move(raw_srcs));
    }
    std::sort(fixpoint_targets.begin(), fixpoint_targets.end());
    std::sort(fixpoint_srcs.begin(), fixpoint_srcs.end());
    std::sort(topo_targets.begin(), topo_targets.end());

    if (!fixpoint_targets.empty()) {
        out << "static const uint32_t cas_fixpoint_targets_arr[] = {\n    ";
        for (size_t k = 0; k < fixpoint_targets.size(); ++k) {
            if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
            out << fixpoint_targets[k] << "U";
        }
        out << "\n};\n\n";

        if (!topo_targets.empty()) {
            out << "static const uint32_t cas_topo_targets_arr[] = {\n    ";
            for (size_t k = 0; k < topo_targets.size(); ++k) {
                if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
                out << topo_targets[k] << "U";
            }
            out << "\n};\n\n";
            out << "static const uint32_t cas_topo_targets_cids[] = {\n    ";
            for (size_t k = 0; k < topo_targets.size(); ++k) {
                uint32_t nid = topo_targets[k];
                uint32_t cid = (nid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[nid]) : nid;
                if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
                out << cid << "U";
            }
            out << "\n};\n\n";
        }

        if (!topo_alias_targets.empty()) {
            out << "static inline void cas_fp_sync_topo_alias(uint32_t tid, uint64_t* __restrict nets) {\n";
            out << "    switch (tid) {\n";
            for (uint32_t nid : topo_alias_targets) {
                uint32_t cid = (nid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[nid]) : nid;
                out << "        case " << nid << "U: ";
                if (cid != nid && cid < num_nets) {
                    out << "nets[" << cid << "U] = nets[" << nid << "U]; ";
                }
                if (cid < fp_amem.size()) {
                    for (size_t oid : fp_amem[cid]) {
                        if (oid != nid && oid != cid && oid < num_nets) {
                            out << "nets[" << oid << "U] = nets[" << nid << "U]; ";
                        }
                    }
                }
                out << "break;\n";
            }
            out << "        default: break;\n";
            out << "    }\n";
            out << "}\n\n";
        }

        std::vector<uint32_t> active_mark_cids;
        {
            std::unordered_set<uint32_t> seen_c;
            for (uint32_t nid : fixpoint_targets) {
                uint32_t cid = (nid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[nid]) : nid;
                if (seen_c.insert(cid).second) {
                    if (net_to_fp_procs.count(cid) || topo_src_set.count(cid)) {
                        active_mark_cids.push_back(cid);
                    }
                }
            }
            std::sort(active_mark_cids.begin(), active_mark_cids.end());
        }
        out << "static inline void cas_fp_mark_net_dirty(uint32_t cid, uint64_t* __restrict dirty_proc_mask, uint64_t* __restrict dirty_topo_mask) {\n";
        if (!active_mark_cids.empty()) {
            out << "    switch (cid) {\n";
            for (uint32_t cid : active_mark_cids) {
                out << "        case " << cid << "U: ";
                auto it_fp = net_to_fp_procs.find(cid);
                if (it_fp != net_to_fp_procs.end()) {
                    for (uint32_t fp_idx : it_fp->second) {
                        out << "dirty_proc_mask[" << (fp_idx >> 6U) << "U] |= " << (1ULL << (fp_idx & 63U)) << "ULL; ";
                    }
                }
                auto it_tc = topo_src_chunk_mask.find(cid);
                if (it_tc != topo_src_chunk_mask.end() && it_tc->second != 0ULL) {
                    out << "if (dirty_topo_mask) *dirty_topo_mask |= " << it_tc->second << "ULL; ";
                }
                out << "break;\n";
            }
            out << "        default: break;\n";
            out << "    }\n";
        }
        out << "}\n\n";

        size_t num_words = (fixpoint_proc_ids.size() + 63U) / 64U;
        if (num_words == 0) num_words = 1;

        for (size_t fp_idx = 0; fp_idx < fixpoint_proc_ids.size(); ++fp_idx) {
            if (fp_proc_is_ast[fp_idx]) {
                out << "extern \"C\" bool eval_fp_ast_proc_" << fixpoint_proc_ids[fp_idx] << "(uint64_t* __restrict nets);\n";
            }
        }
        out << "\n";

        out << "static inline void cas_fp_save_wide(uint32_t nid, uint32_t nw, uint64_t* __restrict dst_a, uint64_t* __restrict dst_b, bool& ok) {\n";
        out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
        out << "    size_t base = (size_t)slot * 32ULL;\n";
        out << "    if (slot == 0xFFFFFFFFU || !_cas_rt.wide_aval || !_cas_rt.wide_bval || base + nw > _cas_rt.wide_words) { ok = false; return; }\n";
        out << "    for (uint32_t k = 0; k < nw; ++k) { dst_a[k] = _cas_rt.wide_aval[base + k]; dst_b[k] = _cas_rt.wide_bval[base + k]; }\n";
        out << "    ok = true;\n";
        out << "}\n";
        out << "static inline bool cas_fp_changed_wide(uint32_t nid, uint32_t nw, const uint64_t* __restrict old_a, const uint64_t* __restrict old_b, bool ok) {\n";
        out << "    if (!ok) return true;\n";
        out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
        out << "    size_t base = (size_t)slot * 32ULL;\n";
        out << "    if (slot == 0xFFFFFFFFU || base + nw > _cas_rt.wide_words) return true;\n";
        out << "    for (uint32_t k = 0; k < nw; ++k) {\n";
        out << "        if (_cas_rt.wide_aval[base + k] != old_a[k] || _cas_rt.wide_bval[base + k] != old_b[k]) return true;\n";
        out << "    }\n";
        out << "    return false;\n";
        out << "}\n\n";
        out << "static inline bool cas_fp_hash_wide(uint32_t nid, uint32_t nw, uint64_t& h1, uint64_t& h2) {\n";
        out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
        out << "    size_t base = (size_t)slot * 32ULL;\n";
        out << "    if (slot == 0xFFFFFFFFU || nw > 32U || !_cas_rt.wide_aval || !_cas_rt.wide_bval || base + nw > _cas_rt.wide_words) {\n";
        out << "        h1 = 0ULL; h2 = 0ULL; return false;\n";
        out << "    }\n";
        out << "    uint64_t a = 14695981039346656037ULL, b = 0x9E3779B97F4A7C15ULL;\n";
        out << "    for (uint32_t k = 0; k < nw; ++k) {\n";
        out << "        a ^= _cas_rt.wide_aval[base + k]; a *= 1099511628211ULL;\n";
        out << "        b ^= _cas_rt.wide_bval[base + k]; b *= 1099511628211ULL;\n";
        out << "        a ^= (b >> 17U);\n";
        out << "    }\n";
        out << "    h1 = a; h2 = b;\n";
        out << "    return true;\n";
        out << "}\n\n";
        std::vector<uint32_t> topo_src_scalar_cids;
        std::vector<uint64_t> topo_src_scalar_masks;
        std::vector<uint32_t> topo_src_wide_cids;
        std::vector<uint32_t> topo_src_wide_nwords;
        std::vector<uint64_t> topo_src_wide_masks;
        topo_src_scalar_cids.reserve(topo_src_chunk_mask.size());
        topo_src_scalar_masks.reserve(topo_src_chunk_mask.size());
        for (const auto& kv : topo_src_chunk_mask) {
            if (kv.second == 0ULL) continue;
            uint32_t cid = kv.first;
            uint32_t w = (netlist && cid < netlist->size()) ? (*netlist)[cid].width : 64U;
            if (w > 64U) {
                topo_src_wide_cids.push_back(cid);
                topo_src_wide_nwords.push_back((w + 63U) / 64U);
                topo_src_wide_masks.push_back(kv.second);
            } else {
                topo_src_scalar_cids.push_back(cid);
                topo_src_scalar_masks.push_back(kv.second);
            }
        }
        if (!topo_src_scalar_cids.empty()) {
            out << "static const uint32_t cas_topo_src_scalar_cids[] = {\n    ";
            for (size_t k = 0; k < topo_src_scalar_cids.size(); ++k) {
                if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
                out << topo_src_scalar_cids[k] << "U";
            }
            out << "\n};\n";
            out << "static const uint64_t cas_topo_src_scalar_masks[] = {\n    ";
            for (size_t k = 0; k < topo_src_scalar_masks.size(); ++k) {
                if (k > 0) out << ((k % 8 == 0) ? ",\n    " : ", ");
                out << topo_src_scalar_masks[k] << "ULL";
            }
            out << "\n};\n\n";
        }
        if (!topo_src_wide_cids.empty()) {
            out << "static const uint32_t cas_topo_src_wide_cids[] = {\n    ";
            for (size_t k = 0; k < topo_src_wide_cids.size(); ++k) {
                if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
                out << topo_src_wide_cids[k] << "U";
            }
            out << "\n};\n";
            out << "static const uint32_t cas_topo_src_wide_nwords[] = {\n    ";
            for (size_t k = 0; k < topo_src_wide_nwords.size(); ++k) {
                if (k > 0) out << ((k % 16 == 0) ? ",\n    " : ", ");
                out << topo_src_wide_nwords[k] << "U";
            }
            out << "\n};\n";
            out << "static const uint64_t cas_topo_src_wide_masks[] = {\n    ";
            for (size_t k = 0; k < topo_src_wide_masks.size(); ++k) {
                if (k > 0) out << ((k % 8 == 0) ? ",\n    " : ", ");
                out << topo_src_wide_masks[k] << "ULL";
            }
            out << "\n};\n\n";
        }
        if (num_topo_chunks > 0) {
            out << "typedef void (*CasTopoChunkFn)(uint64_t* __restrict);\n";
            out << "static const CasTopoChunkFn cas_topo_chunk_fns[] = {\n    ";
            for (size_t c = 0; c < num_topo_chunks; ++c) {
                if (c > 0) out << ((c % 8 == 0) ? ",\n    " : ", ");
                out << "&eval_topo_chunk_" << c;
            }
            out << "\n};\n";
            out << "static const uint32_t cas_topo_chunk_offs[] = {\n    0U";
            uint32_t acc = 0;
            for (size_t c = 0; c < num_topo_chunks; ++c) {
                acc += static_cast<uint32_t>(chunk_targets[c].size());
                out << ", " << acc << "U";
            }
            out << "\n};\n";
            out << "static const uint32_t cas_topo_chunk_tgts[] = {\n    ";
            bool first_t = true;
            for (size_t c = 0; c < num_topo_chunks; ++c) {
                for (uint32_t nid : chunk_targets[c]) {
                    if (!first_t) out << ", ";
                    first_t = false;
                    out << nid << "U";
                }
            }
            if (first_t) out << "0U";
            out << "\n};\n";
            out << "static const uint32_t cas_topo_chunk_cids[] = {\n    ";
            first_t = true;
            for (size_t c = 0; c < num_topo_chunks; ++c) {
                for (uint32_t nid : chunk_targets[c]) {
                    uint32_t cid = (nid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[nid]) : nid;
                    if (!first_t) out << ", ";
                    first_t = false;
                    out << cid << "U";
                }
            }
            if (first_t) out << "0U";
            out << "\n};\n\n";
        }

        out << "extern \"C\" bool eval_comb_fixpoint_native(\n";
        out << "    uint64_t* __restrict nets,\n";
        out << "    const uint8_t* __restrict bval_mask,\n";
        out << "    uint8_t* __restrict modified_flags,\n";
        out << "    uint64_t* __restrict prev_nets,\n";
        out << "    uint64_t* __restrict dirty_proc_mask,\n";
        out << "    uint64_t* __restrict deferred_proc_mask,\n";
        out << "    uint8_t run_topo_entry,\n";
        out << "    uint32_t* __restrict out_mod_list,\n";
        out << "    uint32_t* __restrict out_mod_cnt\n";
        out << ") {\n";
        out << "    *out_mod_cnt = 0U;\n";
        out << "    const size_t M = " << fixpoint_targets.size() << "ULL;\n";
        out << "    const size_t W = " << num_words << "ULL;\n";
        out << "    for (size_t k = 0; k < M; ++k) {\n";
        out << "        uint32_t tid = cas_fixpoint_targets_arr[k];\n";
        out << "        prev_nets[tid] = nets[tid];\n";
        out << "    }\n";
        out << "    for (size_t w = 0; w < W; ++w) deferred_proc_mask[w] = 0ULL;\n";
        out << "    uint32_t fp_dirty_buf[1024];\n";
        out << "    size_t fp_dirty_cnt = 0;\n";
        if (!topo_targets.empty() && num_topo_chunks > 0) {
            out << "    static uint64_t fp_prev_topo_scalar_a[" << std::max<size_t>(1, topo_src_scalar_cids.size()) << "] = {};\n";
            out << "    static uint64_t fp_prev_topo_scalar_b[" << std::max<size_t>(1, topo_src_scalar_cids.size()) << "] = {};\n";
            out << "    static uint64_t fp_prev_topo_wide_h1[" << std::max<size_t>(1, topo_src_wide_cids.size()) << "] = {};\n";
            out << "    static uint64_t fp_prev_topo_wide_h2[" << std::max<size_t>(1, topo_src_wide_cids.size()) << "] = {};\n";
            out << "    static uint8_t fp_prev_topo_wide_ok[" << std::max<size_t>(1, topo_src_wide_cids.size()) << "] = {};\n";
            out << "    static bool fp_topo_init = false;\n";
            out << "    uint64_t dirty_topo_mask = 0ULL;\n";
            out << "    if (run_topo_entry) {\n";
            out << "        if (!fp_topo_init) {\n";
            out << "            dirty_topo_mask = " << (num_topo_chunks == 64 ? std::string("~0ULL") : ("((1ULL << " + std::to_string(num_topo_chunks) + "U) - 1ULL)")) << ";\n";
            out << "            fp_topo_init = true;\n";
            if (!topo_src_scalar_cids.empty() || !topo_src_wide_cids.empty()) {
                out << "        } else {\n";
                if (!topo_src_scalar_cids.empty()) {
                    out << "            for (size_t k = 0; k < " << topo_src_scalar_cids.size() << "ULL; ++k) {\n";
                    out << "                uint32_t cid = cas_topo_src_scalar_cids[k];\n";
                    out << "                uint64_t bv = bval_mask[cid] ? (_cas_rt.nets_bval ? _cas_rt.nets_bval[cid] : ~0ULL) : 0ULL;\n";
                    out << "                if (nets[cid] != fp_prev_topo_scalar_a[k] || bv != fp_prev_topo_scalar_b[k]) {\n";
                    out << "                    dirty_topo_mask |= cas_topo_src_scalar_masks[k];\n";
                    out << "                }\n";
                    out << "            }\n";
                }
                if (!topo_src_wide_cids.empty()) {
                    out << "            for (size_t k = 0; k < " << topo_src_wide_cids.size() << "ULL; ++k) {\n";
                    out << "                uint64_t h1 = 0ULL, h2 = 0ULL;\n";
                    out << "                bool ok = cas_fp_hash_wide(cas_topo_src_wide_cids[k], cas_topo_src_wide_nwords[k], h1, h2);\n";
                    out << "                if (!ok || !fp_prev_topo_wide_ok[k] || h1 != fp_prev_topo_wide_h1[k] || h2 != fp_prev_topo_wide_h2[k]) {\n";
                    out << "                    dirty_topo_mask |= cas_topo_src_wide_masks[k];\n";
                    out << "                }\n";
                    out << "            }\n";
                }
            }
            out << "        }\n";
            out << "    }\n";
            out << "    auto run_dirty_topo = [&]() {\n";
            out << "        if (!dirty_topo_mask) return;\n";
            out << "        for (size_t c = 0; c < " << num_topo_chunks << "ULL; ++c) {\n";
            out << "            if ((dirty_topo_mask & (1ULL << c)) == 0ULL) continue;\n";
            out << "            dirty_topo_mask &= ~(1ULL << c);\n";
            out << "            cas_topo_chunk_fns[c](nets);\n";
            out << "            uint32_t s = cas_topo_chunk_offs[c], e = cas_topo_chunk_offs[c + 1];\n";
            out << "            for (uint32_t k = s; k < e; ++k) {\n";
            out << "                uint32_t tid = cas_topo_chunk_tgts[k];\n";
            out << "                uint64_t nv = nets[tid];\n";
            out << "                if (nv != prev_nets[tid]) {\n";
            out << "                    prev_nets[tid] = nv;\n";
            out << "                    if (!modified_flags[tid]) { modified_flags[tid] = 1; out_mod_list[(*out_mod_cnt)++] = tid; }\n";
            out << "                    if (fp_dirty_cnt == 1024U) { _cas_rt.sync_fp_nets(_cas_rt.eng, nets, fp_dirty_buf, fp_dirty_cnt); fp_dirty_cnt = 0; }\n";
            out << "                    fp_dirty_buf[fp_dirty_cnt++] = tid;\n";
            if (!topo_alias_targets.empty()) {
                out << "                    cas_fp_sync_topo_alias(tid, nets);\n";
            }
            out << "                    cas_fp_mark_net_dirty(cas_topo_chunk_cids[k], dirty_proc_mask, &dirty_topo_mask);\n";
            out << "                }\n";
            out << "            }\n";
            out << "        }\n";
            out << "    };\n";
            out << "    run_dirty_topo();\n";
        }
        out << "    uint64_t cur_mask[" << num_words << "];\n";
        out << "    int iter = 0;\n";
        out << "    bool fp_converged = false;\n";
        out << "    while (iter < 64) {\n";
        out << "        uint64_t any = 0ULL;\n";
        out << "        for (size_t w = 0; w < W; ++w) {\n";
        out << "            cur_mask[w] = dirty_proc_mask[w];\n";
        out << "            dirty_proc_mask[w] = 0ULL;\n";
        out << "            any |= cur_mask[w];\n";
        out << "        }\n";
        out << "        if (!any) { fp_converged = true; break; }\n";
        if (!fixpoint_proc_ids.empty()) {
            out << "        for (size_t w = 0; w < W; ++w) {\n";
            out << "            uint64_t m = cur_mask[w];\n";
            out << "            while (m) {\n";
            out << "                unsigned bit = (unsigned)__builtin_ctzll(m);\n";
            out << "                m &= (m - 1ULL);\n";
            out << "                uint32_t fp_idx = (uint32_t)((w << 6U) + bit);\n";
            out << "                switch (fp_idx) {\n";
            for (size_t fp_idx = 0; fp_idx < fixpoint_proc_ids.size(); ++fp_idx) {
                uint32_t pid = fixpoint_proc_ids[fp_idx];
                out << "                    case " << fp_idx << "U: {\n";
                if (!fp_proc_raw_srcs[fp_idx].empty()) {
                    out << "                        if (";
                    for (size_t s = 0; s < fp_proc_raw_srcs[fp_idx].size(); ++s) {
                        if (s > 0) out << " || ";
                        out << "bval_mask[" << fp_proc_raw_srcs[fp_idx][s] << "U]";
                    }
                    out << ") { deferred_proc_mask[" << (fp_idx >> 6U) << "U] |= " << (1ULL << (fp_idx & 63U)) << "ULL; break; }\n";
                }
                if (fp_proc_is_ast[fp_idx]) {
                    for (size_t ti = 0; ti < fp_proc_targets[fp_idx].size(); ++ti) {
                        uint32_t tid = fp_proc_targets[fp_idx][ti];
                        if (netlist && tid < num_nets && (*netlist)[tid].width > 64) {
                            uint32_t nw = ((*netlist)[tid].width + 63U) >> 6U;
                            out << "                        uint64_t _wa_" << ti << "[" << nw << "], _wb_" << ti << "[" << nw << "]; bool _wok_" << ti << " = false;\n";
                            out << "                        cas_fp_save_wide(" << tid << "U, " << nw << "U, _wa_" << ti << ", _wb_" << ti << ", _wok_" << ti << ");\n";
                        }
                    }
                    if (fp_proc_uses_leaf[fp_idx]) {
                        out << "                        if (fp_dirty_cnt > 0U) { _cas_rt.sync_fp_nets(_cas_rt.eng, nets, fp_dirty_buf, fp_dirty_cnt); fp_dirty_cnt = 0; }\n";
                    }
                    out << "                        if (!eval_fp_ast_proc_" << pid << "(nets)) {\n";
                    for (size_t ti = 0; ti < fp_proc_targets[fp_idx].size(); ++ti) {
                        uint32_t tid = fp_proc_targets[fp_idx][ti];
                        if (!netlist || tid >= num_nets || (*netlist)[tid].width <= 64) {
                            out << "                            nets[" << tid << "U] = prev_nets[" << tid << "U];\n";
                        }
                    }
                    out << "                            deferred_proc_mask[" << (fp_idx >> 6U) << "U] |= " << (1ULL << (fp_idx & 63U)) << "ULL; break;\n";
                    out << "                        }\n";
                } else {
                    out << "                        eval_native_proc_" << pid << "(nets);\n";
                }
                for (size_t ti = 0; ti < fp_proc_targets[fp_idx].size(); ++ti) {
                    uint32_t tid = fp_proc_targets[fp_idx][ti];
                    uint32_t cid = (tid < fp_cmap.size()) ? static_cast<uint32_t>(fp_cmap[tid]) : tid;
                    if (netlist && tid < num_nets && (*netlist)[tid].width > 64) {
                        uint32_t nw = ((*netlist)[tid].width + 63U) >> 6U;
                        out << "                        if (cas_fp_changed_wide(" << tid << "U, " << nw << "U, _wa_" << ti << ", _wb_" << ti << ", _wok_" << ti << ")) {\n";
                        out << "                            cas_fp_mark_net_dirty(" << cid << "U, dirty_proc_mask, " << ((!topo_targets.empty() && num_topo_chunks > 0) ? "&dirty_topo_mask" : "nullptr") << ");\n";
                        out << "                        }\n";
                        continue;
                    }
                    out << "                        if (nets[" << tid << "U] != prev_nets[" << tid << "U]) {\n";
                    out << "                            prev_nets[" << tid << "U] = nets[" << tid << "U];\n";
                    out << "                            if (!modified_flags[" << tid << "U]) { modified_flags[" << tid << "U] = 1; out_mod_list[(*out_mod_cnt)++] = " << tid << "U; }\n";
                    out << "                            if (fp_dirty_cnt == 1024U) { _cas_rt.sync_fp_nets(_cas_rt.eng, nets, fp_dirty_buf, fp_dirty_cnt); fp_dirty_cnt = 0; }\n";
                    out << "                            fp_dirty_buf[fp_dirty_cnt++] = " << tid << "U;\n";
                    if (cid != tid && cid < num_nets) {
                        out << "                            nets[" << cid << "U] = nets[" << tid << "U];\n";
                    }
                    if (cid < fp_amem.size()) {
                        for (size_t oid : fp_amem[cid]) {
                            if (oid != tid && oid != cid && oid < num_nets) {
                                out << "                            nets[" << oid << "U] = nets[" << tid << "U];\n";
                            }
                        }
                    }
                    out << "                            cas_fp_mark_net_dirty(" << cid << "U, dirty_proc_mask, " << ((!topo_targets.empty() && num_topo_chunks > 0) ? "&dirty_topo_mask" : "nullptr") << ");\n";
                    out << "                        }\n";
                }
                out << "                        break;\n";
                out << "                    }\n";
            }
            out << "                    default: break;\n";
            out << "                }\n";
            out << "            }\n";
            out << "        }\n";
            if (!topo_targets.empty() && num_topo_chunks > 0) {
                out << "        run_dirty_topo();\n";
            }
        }
        out << "        iter++;\n";
        out << "    }\n";
        if (!topo_targets.empty() && num_topo_chunks > 0 && (!topo_src_scalar_cids.empty() || !topo_src_wide_cids.empty())) {
            out << "    if (fp_topo_init) {\n";
            if (!topo_src_scalar_cids.empty()) {
                out << "        for (size_t k = 0; k < " << topo_src_scalar_cids.size() << "ULL; ++k) {\n";
                out << "            uint32_t cid = cas_topo_src_scalar_cids[k];\n";
                out << "            fp_prev_topo_scalar_a[k] = nets[cid];\n";
                out << "            fp_prev_topo_scalar_b[k] = bval_mask[cid] ? (_cas_rt.nets_bval ? _cas_rt.nets_bval[cid] : ~0ULL) : 0ULL;\n";
                out << "        }\n";
            }
            if (!topo_src_wide_cids.empty()) {
                out << "        for (size_t k = 0; k < " << topo_src_wide_cids.size() << "ULL; ++k) {\n";
                out << "            fp_prev_topo_wide_ok[k] = cas_fp_hash_wide(cas_topo_src_wide_cids[k], cas_topo_src_wide_nwords[k], fp_prev_topo_wide_h1[k], fp_prev_topo_wide_h2[k]) ? 1 : 0;\n";
                out << "        }\n";
            }
            out << "    }\n";
        }
        out << "    return fp_converged;\n";
        out << "}\n\n";
    }

    auto emit_u32_meta = [&](const char* sym, const std::vector<uint32_t>& vec) {
        out << "extern \"C\" const uint32_t " << sym << "[] = {\n    " << vec.size() << "U";
        for (uint32_t v : vec) out << ", " << v << "U";
        out << "\n};\n\n";
    };
    emit_u32_meta("cas_fixpoint_proc_ids", fixpoint_proc_ids);
    emit_u32_meta("cas_fixpoint_targets", fixpoint_targets);
    emit_u32_meta("cas_fixpoint_srcs", fixpoint_srcs);

    out << "extern \"C\" void eval_cycle_monolithic(\n";
    out << "    uint64_t* __restrict cur,\n";
    out << "    uint64_t* __restrict next,\n";
    out << "    uint8_t* __restrict modified_mask\n";
    out << ") {\n";
    out << "    eval_clock_posedge_native(cur, next, modified_mask);\n";
    for (uint32_t dst_id : claimed_dst_nets) {
        out << "    cur[" << dst_id << "] = next[" << dst_id << "];\n";
    }
    out << "    eval_topological_comb_native(cur);\n";
    out << "}\n\n";

    size_t rca_tbl_size = rcas.empty() ? 1 : rcas.size();
    out << "static NativeEvalFn rca_table[" << rca_tbl_size << "] = {\n";
    if (rcas.empty()) {
        out << "    nullptr\n";
    } else {
        for (size_t i = 0; i < rcas.size(); ++i) {
            out << "    " << rca_fn_ptrs[i] << ",\n";
        }
    }
    out << "};\n\n";

    size_t proc_tbl_size = procs.empty() ? 1 : procs.size();
    out << "static NativeEvalFn proc_table[" << proc_tbl_size << "] = {\n";
    if (procs.empty()) {
        out << "    nullptr\n";
    } else {
        for (size_t i = 0; i < procs.size(); ++i) {
            out << "    " << proc_fn_ptrs[i] << ",\n";
        }
    }
    out << "};\n\n";

    out << "extern \"C\" void get_native_eval_table(NativeEvalFn** rca_tbl, size_t* rca_cnt, NativeEvalFn** proc_tbl, size_t* proc_cnt, NativeSeqEvalFn* seq_fn) {\n";
    out << "    if (rca_tbl) *rca_tbl = rca_table;\n";
    out << "    if (rca_cnt) *rca_cnt = " << rcas.size() << ";\n";
    out << "    if (proc_tbl) *proc_tbl = proc_table;\n";
    out << "    if (proc_cnt) *proc_cnt = " << procs.size() << ";\n";
    out << "    if (seq_fn) *seq_fn = &eval_clock_posedge_native;\n";
    out << "}\n\n";

    auto emit_ptr_table = [&](const char* tname, const char* elem_type, const std::vector<std::string>& ptrs) {
        size_t sz = ptrs.empty() ? 1 : ptrs.size();
        out << "static " << elem_type << " " << tname << "[" << sz << "] = {\n";
        if (ptrs.empty()) out << "    nullptr\n";
        else for (const auto& p : ptrs) out << "    " << p << ",\n";
        out << "};\n\n";
    };
    emit_ptr_table("rca_4s_table", "Native4StateEvalFn", rca_4s_ptrs);
    emit_ptr_table("proc_4s_table", "Native4StateEvalFn", proc_4s_ptrs);
    emit_ptr_table("rca_wide_table", "NativeWideEvalFn", rca_wide_ptrs);
    emit_ptr_table("proc_wide_table", "NativeWideEvalFn", proc_wide_ptrs);
    emit_ptr_table("ast_rca_table", "NativeAstEvalFn", ast_rca_ptrs);
    emit_ptr_table("ast_proc_table", "NativeAstEvalFn", ast_proc_ptrs);

    std::vector<uint32_t> seq_ast_proc_ids;
    if (primary_clk_id != (size_t)-1) {
        for (size_t i = 0; i < procs.size(); ++i) {
            const auto& bp = procs[i];
            if (!bp.proc || bp.proc->type != ProcessType::SEQUENTIAL) continue;
            if (bp.is_native_seq || bp.is_native_seq_ext) continue;
            if (ast_proc_ptrs[i] == "nullptr") continue;
            bool has_primary_clk = false;
            bool other_sens_ok = true;
            for (const auto& sens : bp.proc->sensitivity_list) {
                size_t nid = sens.net_id;
                if (nid == (size_t)-1) {
                    nid = engine.get_net_id(bp.scope, sens.signal_name);
                }
                size_t canon = (nid < engine.get_canonical_net_map().size()) ? engine.get_canonical_net_map()[nid] : nid;
                if (sens.edge == EdgeType::POSEDGE && canon == primary_clk_id) {
                    has_primary_clk = true;
                } else if (sens.edge == EdgeType::NEGEDGE || sens.edge == EdgeType::POSEDGE) {
                    // Allowed async reset edge
                } else {
                    other_sens_ok = false;
                }
            }
            if (has_primary_clk && other_sens_ok) {
                seq_ast_proc_ids.push_back(static_cast<uint32_t>(i));
            }
        }
    }
    emit_u32_meta("cas_seq_ast_proc_ids", seq_ast_proc_ids);
    out << "extern \"C\" void eval_seq_ast_clock_native(void* _eng, void* const* _bp_ptrs) {\n";
    for (uint32_t spid : seq_ast_proc_ids) {
        if (ast_proc_uses_ctx[spid]) {
            out << "    {\n";
            out << "        bool _sw = _cas_rt.enter_proc_ctx(_eng, " << spid << "U);\n";
            out << "        eval_native_ast_proc_" << spid << "(_eng, _bp_ptrs[" << spid << "U]);\n";
            out << "        _cas_rt.exit_proc_ctx(_eng, " << spid << "U, _sw);\n";
            out << "    }\n";
        } else {
            out << "    eval_native_ast_proc_" << spid << "(_eng, _bp_ptrs[" << spid << "U]);\n";
        }
    }
    out << "}\n\n";

    {
        std::unordered_set<uint32_t> primary_ast_set(seq_ast_proc_ids.begin(), seq_ast_proc_ids.end());
        std::unordered_map<uint32_t, std::vector<uint32_t>> extra_by_clk;
        for (size_t i = 0; i < procs.size(); ++i) {
            if (ast_proc_ptrs[i] == "nullptr") continue;
            if (primary_ast_set.count(static_cast<uint32_t>(i))) continue;
            const auto& bp = procs[i];
            if (!bp.proc || bp.proc->type != ProcessType::SEQUENTIAL) continue;
            if (bp.is_native_seq || bp.is_native_seq_ext) continue;
            uint32_t clk_canon = UINT32_MAX;
            size_t pos_cnt = 0;
            bool has_level = false;
            for (const auto& sens : bp.proc->sensitivity_list) {
                if (sens.edge == EdgeType::LEVEL) { has_level = true; break; }
                if (sens.edge == EdgeType::POSEDGE) {
                    size_t nid = sens.net_id;
                    if (nid == (size_t)-1) nid = engine.get_net_id(bp.scope, sens.signal_name);
                    if (nid < engine.netlist.size()) {
                        size_t cid = (nid < engine.get_canonical_net_map().size()) ? engine.get_canonical_net_map()[nid] : nid;
                        clk_canon = static_cast<uint32_t>(cid);
                        pos_cnt++;
                    }
                }
            }
            if (!has_level && pos_cnt == 1 && clk_canon != UINT32_MAX) {
                extra_by_clk[clk_canon].push_back(static_cast<uint32_t>(i));
            }
        }
        std::vector<uint32_t> clk_keys;
        clk_keys.reserve(extra_by_clk.size());
        for (const auto& kv : extra_by_clk) clk_keys.push_back(kv.first);
        std::sort(clk_keys.begin(), clk_keys.end());
        for (size_t gi = 0; gi < clk_keys.size(); ++gi) {
            out << "extern \"C\" void eval_seq_ast_group_" << gi << "(void* _eng, void* const* _bp_ptrs) {\n";
            for (uint32_t spid : extra_by_clk[clk_keys[gi]]) {
                if (ast_proc_uses_ctx[spid]) {
                    out << "    {\n";
                    out << "        bool _sw = _cas_rt.enter_proc_ctx(_eng, " << spid << "U);\n";
                    out << "        eval_native_ast_proc_" << spid << "(_eng, _bp_ptrs[" << spid << "U]);\n";
                    out << "        _cas_rt.exit_proc_ctx(_eng, " << spid << "U, _sw);\n";
                    out << "    }\n";
                } else {
                    out << "    eval_native_ast_proc_" << spid << "(_eng, _bp_ptrs[" << spid << "U]);\n";
                }
            }
            out << "}\n\n";
        }
        out << "typedef void (*NativeSeqAstEvalFn)(void*, void* const*);\n";
        out << "static NativeSeqAstEvalFn seq_ast_group_fns[] = {";
        for (size_t gi = 0; gi < clk_keys.size(); ++gi) {
            if (gi > 0) out << ", ";
            out << "&eval_seq_ast_group_" << gi;
        }
        if (clk_keys.empty()) out << "nullptr";
        out << "};\n";
        out << "extern \"C\" const uint32_t cas_seq_ast_group_meta[] = {\n    " << clk_keys.size() << "U";
        for (uint32_t ck : clk_keys) {
            const auto& pids = extra_by_clk[ck];
            out << ", " << ck << "U, " << pids.size() << "U";
            for (uint32_t pid : pids) out << ", " << pid << "U";
        }
        out << "\n};\n";
        out << "extern \"C\" void get_native_seq_ast_groups(NativeSeqAstEvalFn** fns, size_t* cnt) {\n";
        out << "    if (fns) *fns = seq_ast_group_fns; if (cnt) *cnt = " << clk_keys.size() << ";\n";
        out << "}\n\n";
    }

    out << "extern \"C\" void get_native_ext_tables(Native4StateEvalFn** r4s, size_t* r4c, Native4StateEvalFn** p4s, size_t* p4c, "
        << "NativeWideEvalFn** rw, size_t* rwc, NativeWideEvalFn** pw, size_t* pwc) {\n";
    out << "    if (r4s) *r4s = rca_4s_table; if (r4c) *r4c = " << rcas.size() << ";\n";
    out << "    if (p4s) *p4s = proc_4s_table; if (p4c) *p4c = " << procs.size() << ";\n";
    out << "    if (rw) *rw = rca_wide_table; if (rwc) *rwc = " << rcas.size() << ";\n";
    out << "    if (pw) *pw = proc_wide_table; if (pwc) *pwc = " << procs.size() << ";\n";
    out << "}\n\n";
    out << "CasAstRuntime _cas_rt = {};\n";
    out << "extern \"C\" void cas_set_ast_runtime(const CasAstRuntime* rt) { if (rt) _cas_rt = *rt; }\n";
    out << "extern \"C\" void get_native_ast_tables(NativeAstEvalFn** ar, size_t* arc, NativeAstEvalFn** ap, size_t* apc) {\n";
    out << "    if (ar) *ar = ast_rca_table; if (arc) *arc = " << rcas.size() << ";\n";
    out << "    if (ap) *ap = ast_proc_table; if (apc) *apc = " << procs.size() << ";\n";
    out << "}\n\n";

    out.flush();
    return true;
}

bool NativeCodeGen::generate_comb_source(
    const std::string& output_cpp_path,
    const std::vector<ResolvedContinuousAssign>& rcas,
    std::vector<BoundProcess>& procs,
    size_t num_nets
) {
    std::ofstream out(output_cpp_path);
    if (!out.is_open()) return false;

    out << "// Auto-generated by CAS NativeCodeGen (Sprint J: AVX2 Accelerated)\n";
    out << "#include <cstdint>\n";
    out << "#include <cstddef>\n";
    out << "#include <stdbool.h>\n";
    out << "#if defined(__AVX2__)\n";
    out << "#include <immintrin.h>\n";
    out << "#endif\n\n";
    out << "typedef void (*NativeEvalFn)(uint64_t* __restrict);\n";
    out << "typedef void (*NativeSeqEvalFn)(const uint64_t* __restrict, uint64_t* __restrict, uint8_t* __restrict);\n";
    cas_codegen_ext::emit_ext_helpers(out);

    out << "static inline uint64_t cas_sign_extend64(uint64_t val, uint32_t from_w, uint32_t to_w) {\n";
    out << "    if (from_w >= to_w || from_w == 0 || from_w >= 64) return val;\n";
    out << "    if ((val >> (from_w - 1)) & 1ULL) {\n";
    out << "        uint64_t sign_ext = (~0ULL) << from_w;\n";
    out << "        uint64_t mask = (to_w >= 64) ? ~0ULL : ((1ULL << to_w) - 1ULL);\n";
    out << "        return (val | sign_ext) & mask;\n";
    out << "    }\n";
    out << "    return val;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_sra64(uint64_t a, uint32_t w, uint64_t b, bool is_signed) {\n";
    out << "    if (!is_signed) return (b >= w) ? 0ULL : (a >> b);\n";
    out << "    if (w == 0) return 0ULL;\n";
    out << "    bool sign_bit = (a >> (w - 1)) & 1ULL;\n";
    out << "    if (b >= w) {\n";
    out << "        return sign_bit ? ((w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL)) : 0ULL;\n";
    out << "    }\n";
    out << "    uint64_t res = a >> b;\n";
    out << "    if (sign_bit) {\n";
    out << "        uint64_t fill_mask = (~0ULL) << (w - b);\n";
    out << "        uint64_t width_mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "        res |= (fill_mask & width_mask);\n";
    out << "    }\n";
    out << "    return res;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_parity64(uint64_t v) {\n";
    out << "    return static_cast<uint64_t>(__builtin_parityll(v));\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_replicate64(uint64_t v, uint32_t uw, uint32_t cnt) {\n";
    out << "    if (uw == 0 || cnt == 0) return 0ULL;\n";
    out << "    uint64_t umask = (uw >= 64U) ? ~0ULL : ((1ULL << uw) - 1ULL);\n";
    out << "    uint64_t unit = v & umask;\n";
    out << "    uint64_t res = 0ULL;\n";
    out << "    for (uint32_t i = 0; i < cnt; ++i) res = (res << uw) | unit;\n";
    out << "    return res;\n";
    out << "}\n\n";

    out << "static inline bool cas_dyn_slice_lsb(uint64_t idx_val, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64, int64_t& out_lsb) {\n";
    out << "    int64_t idx = (int64_t)idx_val;\n";
    out << "    if ((flags & 8U) && idx_w > 0 && idx_w < 64U) {\n";
    out << "        uint64_t m = (1ULL << idx_w) - 1ULL;\n";
    out << "        uint64_t v = idx_val & m;\n";
    out << "        if ((v >> (idx_w - 1U)) & 1ULL) v |= (~0ULL << idx_w);\n";
    out << "        idx = (int64_t)v;\n";
    out << "    }\n";
    out << "    int32_t base_right = (int32_t)(uint32_t)(imm64 & 0xFFFFFFFFULL);\n";
    out << "    uint32_t elem_w = (uint32_t)(imm64 >> 32);\n";
    out << "    if (elem_w == 0U) elem_w = 1U;\n";
    out << "    if (flags & 2U) {\n";
    out << "        int64_t lsb = (flags & 1U) ? (idx - ((int64_t)sw - 1) - base_right) : (idx - base_right);\n";
    out << "        if (lsb < 0) return false;\n";
    out << "        out_lsb = lsb;\n";
    out << "        return true;\n";
    out << "    }\n";
    out << "    int64_t rel = (flags & 4U) ? ((int64_t)base_right - idx) : (idx - (int64_t)base_right);\n";
    out << "    if (rel < 0) return false;\n";
    out << "    out_lsb = rel * (int64_t)elem_w;\n";
    out << "    return true;\n";
    out << "}\n\n";

    out << "static inline uint64_t cas_extract_dyn_slice64(uint64_t v, uint32_t vw, uint64_t idx_val, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64) {\n";
    out << "    int64_t lsb = 0;\n";
    out << "    if (!cas_dyn_slice_lsb(idx_val, idx_w, sw, flags, imm64, lsb)) return 0ULL;\n";
    out << "    if (lsb >= 64 || (uint64_t)lsb >= vw) return 0ULL;\n";
    out << "    uint64_t mask = (sw >= 64U) ? ~0ULL : ((1ULL << sw) - 1ULL);\n";
    out << "    return (v >> lsb) & mask;\n";
    out << "}\n\n";

    std::vector<std::string> rca_fn_ptrs(rcas.size(), "nullptr");
    for (size_t i = 0; i < rcas.size(); ++i) {
        if (decompile_rca(rcas[i], i, num_nets, nullptr, nullptr, out)) {
            rca_fn_ptrs[i] = "&eval_native_rca_" + std::to_string(i);
        }
    }

    std::vector<std::string> proc_fn_ptrs(procs.size(), "nullptr");
    for (size_t i = 0; i < procs.size(); ++i) {
        if (decompile_proc(procs[i], i, num_nets, nullptr, out)) {
            proc_fn_ptrs[i] = "&eval_native_proc_" + std::to_string(i);
        }
    }

    out << "extern \"C\" void eval_clock_posedge_native(\n";
    out << "    const uint64_t* __restrict cur,\n";
    out << "    uint64_t* __restrict next,\n";
    out << "    uint8_t* __restrict modified_mask\n";
    out << ") {\n";
    out << "}\n\n";

    out << "extern \"C\" void eval_topological_comb_native(uint64_t* __restrict nets) {\n";
    for (size_t i = 0; i < rcas.size(); ++i) {
        if (rca_fn_ptrs[i] != "nullptr") {
            out << "    eval_native_rca_" << i << "(nets);\n";
        }
    }
    out << "}\n\n";

    out << "extern \"C\" void eval_cycle_monolithic(\n";
    out << "    uint64_t* __restrict cur,\n";
    out << "    uint64_t* __restrict next,\n";
    out << "    uint8_t* __restrict modified_mask\n";
    out << ") {\n";
    out << "    eval_clock_posedge_native(cur, next, modified_mask);\n";
    out << "    eval_topological_comb_native(cur);\n";
    out << "}\n\n";

    size_t rca_tbl_size = rcas.empty() ? 1 : rcas.size();
    out << "static NativeEvalFn rca_table[" << rca_tbl_size << "] = {\n";
    if (rcas.empty()) {
        out << "    nullptr\n";
    } else {
        for (size_t i = 0; i < rcas.size(); ++i) {
            out << "    " << rca_fn_ptrs[i] << ",\n";
        }
    }
    out << "};\n\n";

    size_t proc_tbl_size = procs.empty() ? 1 : procs.size();
    out << "static NativeEvalFn proc_table[" << proc_tbl_size << "] = {\n";
    if (procs.empty()) {
        out << "    nullptr\n";
    } else {
        for (size_t i = 0; i < procs.size(); ++i) {
            out << "    " << proc_fn_ptrs[i] << ",\n";
        }
    }
    out << "};\n\n";

    out << "extern \"C\" void get_native_eval_table(NativeEvalFn** rca_tbl, size_t* rca_cnt, NativeEvalFn** proc_tbl, size_t* proc_cnt, NativeSeqEvalFn* seq_fn) {\n";
    out << "    if (rca_tbl) *rca_tbl = rca_table;\n";
    out << "    if (rca_cnt) *rca_cnt = " << rcas.size() << ";\n";
    out << "    if (proc_tbl) *proc_tbl = proc_table;\n";
    out << "    if (proc_cnt) *proc_cnt = " << procs.size() << ";\n";
    out << "    if (seq_fn) *seq_fn = &eval_clock_posedge_native;\n";
    out << "}\n\n";

    out.flush();
    return true;
}
