#pragma once
#include <cstdint>
#include <cstddef>
#include <ostream>
#include <string>
#include <vector>

class Engine;
struct BoundProcess;
struct ResolvedContinuousAssign;
struct ExpressionNode;
struct StatementNode;

typedef void (*NativeAstEvalFn)(void* engine_ptr, void* item_ptr);

struct CasAstRuntime {
    uint64_t* nets_u64 = nullptr;
    const uint8_t* nets_bval_mask = nullptr;
    void* const* exprs = nullptr;
    void* const* stmts = nullptr;
    const char* const* scopes = nullptr;
    uint64_t (*eval_expr_u64)(void* eng, void* expr_ptr, const char* scope_cstr, uint64_t* out_bval, uint32_t* out_w) = nullptr;
    void (*write_net_u64)(void* eng, uint32_t net_id, uint64_t val) = nullptr;
    void (*exec_stmt)(void* eng, void* stmt_ptr, void* bp_ptr) = nullptr;
    void (*eval_rca_ast)(void* eng, void* rca_ptr) = nullptr;
};

class AstNativeCodeGen {
public:
    static void emit_ast_runtime_header(std::ostream& out);

    static bool decompile_ast_rca(
        const ResolvedContinuousAssign& rca,
        size_t id,
        Engine& engine,
        std::vector<void*>& out_exprs,
        std::vector<std::string>& out_scopes,
        std::ostream& out
    );

    static bool decompile_ast_proc(
        const BoundProcess& bp,
        size_t id,
        Engine& engine,
        std::vector<void*>& out_exprs,
        std::vector<void*>& out_stmts,
        std::vector<std::string>& out_scopes,
        std::ostream& out
    );

private:
    struct LowerCtx;
    static bool lower_expr(ExpressionNode* node, LowerCtx& ctx, std::string& out_cpp, uint32_t& out_w, bool& out_s, uint32_t hint_w = 0);
    static bool lower_stmt(StatementNode* stmt, LowerCtx& ctx, std::ostream& out, int indent);
};
