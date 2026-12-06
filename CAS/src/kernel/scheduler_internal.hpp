#pragma once
#include "../../include/kernel/scheduler.hpp"
#include "../../include/engine.hpp"
#include "../../include/kernel/logic_ops.hpp"
#include "../../include/frontend/lexer.hpp"
#include "../../include/kernel/trace_buffer.hpp"
#include "../../include/kernel/simd_ops.hpp"
#include "../../include/kernel/vpi_runtime.hpp"
#include <set>
#include <unordered_map>
#include <vector>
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
    double sim_total_ms = 0.0;
    double slot_prep_ms = 0.0;
    double time_wheel_pop_ms = 0.0;
    double step_proc_due_ms = 0.0;
    double eval_seq_total_ms = 0.0;
    double timing_clocking_intra_ms = 0.0;
    double resume_wait_ms = 0.0;
    double pending_active_ms = 0.0;
    double commit_nba_total_ms = 0.0;
    double sva_eval_ms = 0.0;
    double reactive_step_ms = 0.0;
    double check_prog_ms = 0.0;
    double vcd_dump_ms = 0.0;
    double check_monitor_ms = 0.0;
    double net_commit_scan_ms = 0.0;
    uint64_t seq_native_calls = 0;
    uint64_t seq_fallback_calls = 0;
    uint64_t rca_native_calls = 0;
    uint64_t rca_bc_calls = 0;
    uint64_t rca_ast_calls = 0;
    uint64_t proc_native_calls = 0;
    uint64_t proc_bc_calls = 0;
    uint64_t proc_ast_calls = 0;
    bool audit_hot_procs = false;
    std::unordered_map<uint32_t, std::pair<uint64_t, double>> hot_proc_ast;
    std::unordered_map<uint32_t, std::pair<uint64_t, double>> hot_proc_native;
    std::unordered_map<uint32_t, std::pair<uint64_t, double>> hot_rca_ast;
    std::unordered_map<uint32_t, std::pair<uint64_t, double>> hot_seq_fb;
    double seq_fb_ast_proc_ms = 0.0;
    double seq_fb_interp_ms = 0.0;
    uint64_t seq_fb_ast_proc_calls = 0;
    uint64_t seq_fb_interp_calls = 0;

    static CasNativeProfile& instance() {
        static CasNativeProfile inst;
        static bool init = false;
        if (!init) {
            inst.enabled = (std::getenv("CAS_NATIVE_PROFILE") != nullptr);
            inst.audit_hot_procs = (std::getenv("CAS_AUDIT_HOT_PROCS") != nullptr);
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

inline void sync_net_to_native(size_t id, const Net& net,
                               std::vector<uint64_t>& nets_a, std::vector<uint64_t>& nets_b,
                               std::vector<uint64_t>& wide_a, std::vector<uint64_t>& wide_b,
                               std::vector<uint8_t>& bval_mask,
                               const std::vector<uint32_t>& wide_slot) {
    if (id < nets_a.size()) nets_a[id] = net.value.aval;
    if (id < nets_b.size()) nets_b[id] = net.value.bval;
    bool has_b = (net.value.bval != 0);
    if (net.width > 64 && net.width <= 2048 && id < wide_slot.size()) {
        uint32_t slot = wide_slot[id];
        if (slot != UINT32_MAX && static_cast<size_t>(slot) * 32ULL + 31ULL < wide_a.size()) {
            size_t base = static_cast<size_t>(slot) * 32ULL;
            size_t nw = (net.width + 63) / 64;
            for (size_t w = 0; w < nw && w < 32; ++w) {
                uint64_t a = (w < net.value.wide_aval.size()) ? net.value.wide_aval[w] : ((w == 0) ? net.value.aval : 0ULL);
                uint64_t b = (w < net.value.wide_bval.size()) ? net.value.wide_bval[w] : ((w == 0) ? net.value.bval : 0ULL);
                wide_a[base + w] = a;
                wide_b[base + w] = b;
                if (b != 0) has_b = true;
            }
        }
    }
    if (id < bval_mask.size()) bval_mask[id] = has_b ? 1 : 0;
}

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
