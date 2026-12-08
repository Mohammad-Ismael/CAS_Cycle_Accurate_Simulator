#pragma once
#include <string>
#include <cstdint>
#include <cstddef>
#include "kernel/codegen.hpp"
#include "kernel/ast_codegen.hpp"
#include <vector>
#include <unordered_map>

typedef void (*NativeEvalFn)(uint64_t* __restrict);
typedef void (*Native4StateEvalFn)(uint64_t* __restrict aval, uint64_t* __restrict bval);
typedef void (*NativeWideEvalFn)(const uint64_t* __restrict nets_a, const uint64_t* __restrict nets_b, uint64_t* __restrict wide_a, uint64_t* __restrict wide_b);
typedef void (*NativeSeqEvalFn)(const uint64_t* __restrict cur, uint64_t* __restrict next, uint8_t* __restrict modified_mask);
typedef void (*NativeSeqSafeEvalFn)(const uint64_t* __restrict cur, uint64_t* __restrict next, uint8_t* __restrict modified_mask, const uint8_t* __restrict bval_mask, uint8_t* __restrict proc_fired);
typedef void (*NativeSeqExtEvalFn)(const uint64_t* __restrict nets_a, const uint64_t* __restrict nets_b,
                                   uint64_t* __restrict next_a, uint64_t* __restrict next_b,
                                   const uint64_t* __restrict wide_a, const uint64_t* __restrict wide_b,
                                   uint64_t* __restrict next_wide_a, uint64_t* __restrict next_wide_b,
                                   uint8_t* __restrict modified_mask);
typedef void (*NativeSeqAstEvalFn)(void* eng, void* const* bp_ptrs);
typedef void (*NativeTopologicalEvalFn)(uint64_t* __restrict);
typedef bool (*NativeCombFixpointFn)(uint64_t* __restrict, const uint8_t* __restrict, uint8_t* __restrict, uint64_t* __restrict, uint64_t* __restrict, uint64_t* __restrict, uint8_t, uint32_t* __restrict, uint32_t* __restrict);
typedef void (*NativeWholeCycleFn)(uint64_t* __restrict cur, uint64_t* __restrict next, uint8_t* __restrict modified_mask);

struct NativeDispatchTable {
    void* dl_handle = nullptr;
    NativeEvalFn* rca_table = nullptr;
    size_t rca_count = 0;
    NativeEvalFn* proc_table = nullptr;
    size_t proc_count = 0;
    Native4StateEvalFn* rca_4s_table = nullptr;
    size_t rca_4s_count = 0;
    Native4StateEvalFn* proc_4s_table = nullptr;
    size_t proc_4s_count = 0;
    NativeWideEvalFn* rca_wide_table = nullptr;
    size_t rca_wide_count = 0;
    NativeWideEvalFn* proc_wide_table = nullptr;
    size_t proc_wide_count = 0;
    NativeAstEvalFn* ast_rca_table = nullptr;
    size_t ast_rca_count = 0;
    NativeAstEvalFn* ast_proc_table = nullptr;
    size_t ast_proc_count = 0;
    void (*set_ast_runtime_fn)(const CasAstRuntime*) = nullptr;
    std::vector<void*> ast_exprs;
    std::vector<void*> ast_stmts;
    std::vector<std::string> ast_scopes;
    std::vector<const char*> ast_scope_cstrs;
    std::vector<void*> ast_mems;
    std::vector<std::string> ast_mem_names;
    std::vector<const char*> ast_mem_name_cstrs;
    CasAstRuntime ast_runtime;
    std::vector<uint32_t> topo_rca_order;
    std::unordered_map<uint32_t, std::vector<uint32_t>> topo_ast_rca_srcs;
    NativeSeqEvalFn seq_clock_fn = nullptr;
    NativeSeqSafeEvalFn seq_safe_clock_fn = nullptr;
    NativeSeqExtEvalFn seq_ext_clock_fn = nullptr;
    NativeSeqAstEvalFn seq_ast_clock_fn = nullptr;
    std::vector<uint32_t> seq_ast_pids;
    struct SeqAstClockGroup {
        uint32_t clk_canon = 0;
        NativeSeqAstEvalFn fn = nullptr;
        std::vector<uint32_t> pids;
    };
    std::vector<SeqAstClockGroup> seq_ast_groups;
    std::vector<void*> bp_ptrs;
    NativeTopologicalEvalFn topological_comb_fn = nullptr;
    NativeCombFixpointFn comb_fixpoint_fn = nullptr;
    std::vector<uint32_t> fixpoint_proc_ids;
    std::vector<uint32_t> fixpoint_targets;
    std::vector<uint32_t> fixpoint_srcs;
    NativeWholeCycleFn whole_cycle_fn = nullptr;
    bool is_active = false;

    NativeDispatchTable() = default;
    ~NativeDispatchTable();

    NativeDispatchTable(const NativeDispatchTable&) = delete;
    NativeDispatchTable& operator=(const NativeDispatchTable&) = delete;
    NativeDispatchTable(NativeDispatchTable&& other) noexcept;
    NativeDispatchTable& operator=(NativeDispatchTable&& other) noexcept;
};

class NativeJIT {
public:
    static bool compile_and_load(
        const std::string& cpp_path,
        const std::string& so_path,
        NativeDispatchTable& out_table
    );
};
