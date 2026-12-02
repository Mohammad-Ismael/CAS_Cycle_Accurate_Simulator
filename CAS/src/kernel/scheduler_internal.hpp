#pragma once
#include "../../include/kernel/scheduler.hpp"
#include "../../include/engine.hpp"
#include "../../include/kernel/logic_ops.hpp"
#include "../../include/frontend/lexer.hpp"
#include "../../include/kernel/trace_buffer.hpp"
#include "../../include/kernel/simd_ops.hpp"
#include "../../include/kernel/vpi_runtime.hpp"
#include <set>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cstdlib>

struct CasNativeProfile {
    bool enabled = false;
    double seq_native_ms = 0.0;
    double seq_fallback_ms = 0.0;
    double commit_nba_ms = 0.0;
    double propagate_comb_ms = 0.0;
    double comb_topo_ms = 0.0;
    double comb_slice_ms = 0.0;
    double comb_rca_native_ms = 0.0;
    double comb_rca_bc_ms = 0.0;
    double comb_rca_ast_ms = 0.0;
    double comb_proc_native_ms = 0.0;
    double comb_proc_bc_ms = 0.0;
    double comb_proc_ast_ms = 0.0;
    uint64_t seq_native_calls = 0;
    uint64_t seq_fallback_calls = 0;
    uint64_t rca_native_calls = 0;
    uint64_t rca_bc_calls = 0;
    uint64_t rca_ast_calls = 0;
    uint64_t proc_native_calls = 0;
    uint64_t proc_bc_calls = 0;
    uint64_t proc_ast_calls = 0;

    static CasNativeProfile& instance() {
        static CasNativeProfile inst;
        static bool init = false;
        if (!init) {
            inst.enabled = (std::getenv("CAS_NATIVE_PROFILE") != nullptr);
            init = true;
        }
        return inst;
    }
};

struct StratifiedScheduler::ProcessContextGuard {
    Engine& engine;
    size_t pid;
    bool swapped = false;
    ProcessContextGuard(Engine& eng, size_t p) : engine(eng), pid(p) {
        auto& gctx = engine.evaluator.get_expr_eval().get_context();
        if (pid < engine.processes.size() && (gctx.depth() > 0 || engine.processes[pid].local_ctx.depth() > 0)) {
            std::swap(gctx, engine.processes[pid].local_ctx);
            swapped = true;
        }
    }
    ~ProcessContextGuard() {
        if (pid < engine.processes.size()) {
            auto& gctx = engine.evaluator.get_expr_eval().get_context();
            if (swapped || gctx.depth() > 0) {
                std::swap(gctx, engine.processes[pid].local_ctx);
            }
        }
    }
};

extern bool comb_dirty;

inline void flatten_task_statements(StatementNode* stmt, std::vector<StatementNode*>& out) {
    if (!stmt) return;
    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        for (auto& s : blk->statements) {
            flatten_task_statements(s.get(), out);
        }
    } else {
        out.push_back(stmt);
    }
}
