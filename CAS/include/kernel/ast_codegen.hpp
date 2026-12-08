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
struct PackedStructType;
struct StructMember;
struct VariableDimMetadata;
struct MemoryArray;

typedef void (*NativeAstEvalFn)(void* engine_ptr, void* item_ptr);

struct CasAstRuntime {
    void* eng = nullptr;
    uint64_t* nets_u64 = nullptr;
    const uint64_t* nets_bval = nullptr;
    const uint8_t* nets_bval_mask = nullptr;
    const uint64_t* wide_aval = nullptr;
    const uint64_t* wide_bval = nullptr;
    const uint32_t* wide_slot = nullptr;
    size_t wide_words = 0;
    void* const* exprs = nullptr;
    void* const* stmts = nullptr;
    const char* const* scopes = nullptr;
    uint64_t (*eval_expr_u64)(void* eng, void* expr_ptr, const char* scope_cstr, uint64_t* out_bval, uint32_t* out_w) = nullptr;
    void (*write_net_u64)(void* eng, uint32_t net_id, uint64_t val) = nullptr;
    void (*write_net_slice_u64)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val) = nullptr;
    void (*exec_stmt)(void* eng, void* stmt_ptr, void* bp_ptr) = nullptr;
    void (*eval_rca_ast)(void* eng, void* rca_ptr) = nullptr;
    void (*write_wide_fill)(void* eng, uint32_t net_id, uint64_t fill_word) = nullptr;
    void (*copy_wide_net)(void* eng, uint32_t dst_id, uint32_t src_id) = nullptr;
    void (*write_wide_words)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words) = nullptr;
    uint64_t (*read_huge_slice_u64)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t* out_bval) = nullptr;
    void (*write_huge_slice_4s)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words) = nullptr;
    void (*write_net_slice_4s)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval) = nullptr;
    void* const* mems = nullptr;
    const char* const* mem_names = nullptr;
    uint64_t (*read_mem_u64)(void* eng, void* mem_ptr, int64_t idx, uint64_t* out_bval) = nullptr;
    uint64_t (*read_mem_word)(void* mem_ptr, int64_t idx, uint32_t word_idx, uint64_t* out_bval) = nullptr;
    void (*write_mem_u64)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val) = nullptr;
    void (*write_mem_slice_u64)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val) = nullptr;
    void (*write_mem_words)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words) = nullptr;
    void (*write_mem_slice_words)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words) = nullptr;
    void (*copy_mem)(void* eng, void* dst_mem, const char* dst_name, void* src_mem) = nullptr;
    void (*fill_mem)(void* eng, void* mem_ptr, const char* mem_name, uint64_t fill_word) = nullptr;
    void (*copy_huge_slice)(void* eng, uint32_t dst_id, uint32_t dst_lsb, uint32_t width, uint32_t src_id) = nullptr;
    void (*nba_net_u64)(void* eng, uint32_t net_id, uint64_t val) = nullptr;
    void (*nba_net_slice_u64)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val) = nullptr;
    void (*nba_net_slice_4s)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval) = nullptr;
    void (*nba_wide_fill)(void* eng, uint32_t net_id, uint64_t fill_word) = nullptr;
    void (*nba_copy_wide_net)(void* eng, uint32_t dst_id, uint32_t src_id) = nullptr;
    void (*nba_wide_words)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words) = nullptr;
    void (*nba_wide_words_4s)(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words) = nullptr;
    void (*nba_mem_u64)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val) = nullptr;
    void (*nba_mem_slice_u64)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val) = nullptr;
    void (*nba_mem_words)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words) = nullptr;
    void (*nba_mem_slice_words)(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words) = nullptr;
    void (*sync_fp_nets)(void* eng, const uint64_t* nets, const uint32_t* nids, size_t count) = nullptr;
    void (*copy_from_huge_slice)(void* eng, uint32_t dst_id, uint32_t src_id, uint32_t src_lsb, uint32_t width) = nullptr;
    bool (*enter_proc_ctx)(void* eng, uint32_t pid) = nullptr;
    void (*exit_proc_ctx)(void* eng, uint32_t pid, bool swapped) = nullptr;
    void (*set_local_u64)(void* eng, const char* name, uint32_t width, uint64_t val, bool is_signed, const char* type_name) = nullptr;
    uint64_t (*get_local_u64)(void* eng, const char* name, uint64_t fallback, bool* out_xz) = nullptr;
    void (*exec_proc)(void* eng, void* bp) = nullptr;
    void (*push_local_frame)(void* eng) = nullptr;
    void (*pop_local_frame)(void* eng) = nullptr;
    const uint32_t* nba_queued_gen = nullptr;
    const uint32_t* nba_gen_ptr = nullptr;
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
        std::ostream& out,
        bool* out_topo_eligible = nullptr,
        std::vector<uint32_t>* out_read_nids = nullptr,
        std::string* out_topo_body = nullptr
    );

    static bool decompile_ast_proc(
        const BoundProcess& bp,
        size_t id,
        Engine& engine,
        std::vector<void*>& out_exprs,
        std::vector<void*>& out_stmts,
        std::vector<std::string>& out_scopes,
        std::ostream& out,
        bool* out_fp_eligible = nullptr,
        std::vector<uint32_t>* out_read_nids = nullptr,
        std::vector<uint32_t>* out_write_nids = nullptr,
        bool* out_fp_uses_leaf = nullptr
    );

private:
    struct LowerCtx;
    static bool lower_expr(ExpressionNode* node, LowerCtx& ctx, std::string& out_cpp, uint32_t& out_w, bool& out_s, uint32_t hint_w = 0);
    static bool lower_wide_expr(ExpressionNode* node, LowerCtx& ctx, std::vector<std::string>& out_words, uint32_t& out_w);
    static bool lower_wide_expr_4s(ExpressionNode* node, LowerCtx& ctx, std::vector<std::string>& out_a, std::vector<std::string>& out_b, uint32_t& out_w, uint32_t hint_w = 0);
    static bool lower_stmt(StatementNode* stmt, LowerCtx& ctx, std::ostream& out, int indent);
    static bool lookup_const_u64(const Engine& engine, const std::string& scope, const std::string& name, uint64_t& out_v, uint32_t& out_w, bool& out_s);
    static bool eval_const_i64(ExpressionNode* expr, Engine& engine, const std::string& scope, int64_t& out, const LowerCtx* ctx = nullptr);
    static const PackedStructType* find_struct(const Engine& engine, const std::string& scope, const std::string& tname);
    static const VariableDimMetadata* find_vdm(const Engine& engine, const std::string& scope, const std::string& name);
    static bool resolve_nested_member(const Engine& engine, const std::string& scope, const PackedStructType* st, const std::string& member_path, uint32_t& out_off, uint32_t& out_w, bool& out_s, std::string* out_leaf_type = nullptr, const StructMember** out_leaf_sm = nullptr);
    static bool resolve_member_on_net(Engine& engine, const std::string& scope, const std::string& var_name, const std::string& net_type_name, uint32_t net_width, const std::string& member_path, ExpressionNode* idx_expr, bool has_mem_sel, ExpressionNode* mem_msb, ExpressionNode* mem_lsb, bool is_part_sel, bool is_plus_colon, bool is_minus_colon, uint32_t& out_off, uint32_t& out_w, bool& out_s, const LowerCtx* ctx = nullptr, bool allow_member_arr = false, bool force_member_arr = false, std::string* out_leaf_type = nullptr);
    static bool resolve_net_slice_expr(ExpressionNode* expr, const LowerCtx& ctx, uint32_t& out_nid, uint32_t& out_off, uint32_t& out_w, bool& out_s, std::string& out_type);
    static bool resolve_const_slice(ExpressionNode* msb_expr, ExpressionNode* lsb_expr, bool is_part_sel, bool is_plus_colon, bool is_minus_colon, const VariableDimMetadata* vdm, uint32_t container_w, Engine& engine, const std::string& scope, uint32_t& out_lsb, uint32_t& out_w, const LowerCtx* ctx = nullptr);
    static MemoryArray* resolve_memory_ptr(Engine& engine, const std::string& scope, const std::string& name, std::string& out_scoped);
};
