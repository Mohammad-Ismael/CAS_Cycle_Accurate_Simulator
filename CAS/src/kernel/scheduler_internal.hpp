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
