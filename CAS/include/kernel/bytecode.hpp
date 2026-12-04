#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include <memory>
#include <unordered_map>
#include "../common/logic_val.hpp"

struct MemoryArray;

enum class Opcode : uint8_t {
    PUSH_NET_U64,      // Push 2-state 64-bit value from netlist[net_id]
    PUSH_NET_VAL,      // Push full LogicVal from netlist[net_id]
    PUSH_CONST_U64,    // Push immediate 64-bit constant
    PUSH_CONST_VAL,    // Push immediate LogicVal
    LOAD_LOCAL,        // Push local register slot[arg0]
    STORE_LOCAL,       // Pop value and store into local register slot[arg0]
    LOAD_MEM_WORD,     // Pop addr, push mem_table[arg0]->get_word(addr)
    ADD, SUB, MUL, DIV, MOD,
    AND, OR, XOR, XNOR,
    SHL, SHR, SRA,
    EQ, NE, LT, LE, GT, GE,
    CASE_EQ, CASE_NE,
    CASEZ_EQ, CASEX_EQ,
    LOGIC_AND, LOGIC_OR,
    NOT, BIT_NOT, NEG,
    RED_AND, RED_OR, RED_XOR, RED_NAND, RED_NOR, RED_XNOR,
    TERNARY_MUX,       // cond ? true_val : false_val
    EXTRACT_SLICE,     // [msb:lsb]
    EXTRACT_DYN_SLICE, // Pop idx, pop base_val, extract dynamic slice
    CONCAT,
    REPLICATE,         // {count{val}}
    CAST,              // width / signedness cast
    STORE_NET_U64,     // Pop uint64_t from stack and write to netlist[net_id]
    STORE_NET_VAL,     // Pop LogicVal from stack and write to netlist[net_id]
    STORE_NET_SLICE,   // Pop value and deposit into netlist[net_id][lsb +: slice_w]
    STORE_NET_DYN_SLICE, // Pop rhs, pop idx, deposit into netlist[net_id] dynamic slice
    NBA_NET_U64,       // Pop uint64_t from stack and schedule NBA to netlist[net_id]
    NBA_NET_VAL,       // Pop LogicVal from stack and schedule NBA to netlist[net_id]
    NBA_NET_SLICE,     // Pop value and schedule NBA slice into netlist[net_id][lsb +: slice_w]
    NBA_NET_DYN_SLICE, // Pop rhs, pop idx, schedule NBA dynamic slice into netlist[net_id]
    STORE_MEM_WORD,    // Pop rhs, pop addr, write mem_table[arg0]
    STORE_MEM_SLICE,   // Pop rhs, pop addr, write slice of mem_table[arg0]
    NBA_MEM_WORD,      // Pop rhs, pop addr, schedule NBA to mem_table[arg0]
    NBA_MEM_SLICE,     // Pop rhs, pop addr, schedule NBA slice to mem_table[arg0]
    JUMP,              // Unconditional jump by relative offset
    JUMP_IF_ZERO,      // Pop condition; if 0, jump by relative offset
    DONE
};

struct BytecodeInst {
    Opcode op = Opcode::DONE;
    uint32_t arg0 = 0;   // net_id, slice width, concat count, or operand width
    uint32_t arg1 = 0;   // slice lsb, or auxiliary flags (e.g. is_signed)
    uint64_t imm64 = 0;  // immediate constant (for 2-state)
    LogicVal imm_val;    // immediate constant (for 4-state LogicVal)

    BytecodeInst() = default;
    BytecodeInst(Opcode o, uint32_t a0 = 0, uint32_t a1 = 0, uint64_t imm = 0, LogicVal val = LogicVal())
        : op(o), arg0(a0), arg1(a1), imm64(imm), imm_val(std::move(val)) {}
};

struct CompiledMemRef {
    MemoryArray* ptr = nullptr;
    std::string scoped_name;
};

struct CompiledExpr {
    std::vector<BytecodeInst> instructions;
    std::vector<CompiledMemRef> mem_table;
    uint32_t num_locals = 0;
    bool is_compiled = false;
    bool is_pure_2state_64 = false;
    uint32_t result_width = 0;
    bool result_signed = false;
};

class Engine;
struct ExpressionNode;
struct StatementNode;
struct BoundProcess;

class BytecodeCompiler {
    friend class AstNativeCodeGen;
private:
    struct CompileContext;
    static bool lookup_const_val(const Engine& engine, const std::string& scope, const std::string& name, LogicVal& out_cv, bool allow_param_map = true);
    static bool lookup_const_i64(const Engine& engine, const std::string& scope, const std::string& name, int64_t& out_v);
    static bool compile_node(ExpressionNode* node, CompileContext& ctx, uint32_t& out_width, bool& out_signed, uint32_t hint_width = 0);
    static bool compile_statement(StatementNode* stmt, CompileContext& ctx);
    static bool compile_statements(const std::vector<std::unique_ptr<StatementNode>>& stmts, CompileContext& ctx);
public:
    static CompiledExpr compile(ExpressionNode* expr, const std::string& scope, Engine& engine, uint32_t target_width, bool target_signed);
    static bool compile_process(BoundProcess& bp, Engine& engine);
};
