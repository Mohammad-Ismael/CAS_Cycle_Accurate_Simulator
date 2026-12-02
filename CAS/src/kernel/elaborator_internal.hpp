#pragma once
#include "../../include/kernel/elaborator.hpp"
#include "../../include/tracer/vcd_dumper.hpp"
#include "../../include/frontend/parser.hpp"
#include "../../include/kernel/expr_evaluator.hpp"
#include "../../include/kernel/logic_ops.hpp"
#include <stdexcept>
#include <unordered_set>
#include <queue>
#include <functional>
#include <cmath>

inline bool stmt_has_timing_control(const StatementNode* stmt) {
    if (!stmt) return false;
    if (dynamic_cast<const DelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const CycleDelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const EventControlStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitConditionStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitEventTriggeredStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitForkStatementNode*>(stmt)) return true;
    if (dynamic_cast<const TaskCallNode*>(stmt)) return true;
    if (dynamic_cast<const VoidCastStatementNode*>(stmt)) return true;
    if (dynamic_cast<const FinishStatementNode*>(stmt)) return true;
    if (dynamic_cast<const SeverityTaskStatementNode*>(stmt)) return true;
    if (dynamic_cast<const ExitStatementNode*>(stmt)) return true;
    if (auto ba = dynamic_cast<const BlockingAssignNode*>(stmt)) {
        if (ba->intra_delay > 0 || ba->has_intra_event) return true;
    }
    if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(stmt)) {
        if (nba->intra_delay > 0 || nba->has_intra_event) return true;
    }
    if (auto ma = dynamic_cast<const MemAssignNode*>(stmt)) {
        if (ma->intra_delay > 0 || ma->has_intra_event) return true;
    }
    if (auto blk = dynamic_cast<const BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) {
            if (stmt_has_timing_control(s.get())) return true;
        }
        return false;
    }
    if (auto fork_node = dynamic_cast<const ForkStatementNode*>(stmt)) {
        if (fork_node->join_type == JoinType::JOIN_NONE) {
            return false;
        }
        for (const auto& s : fork_node->branches) {
            if (auto dly = dynamic_cast<const DelayStatementNode*>(s.get())) {
                if (dly->delay == 0) {
                    if (fork_node->join_type == JoinType::JOIN_ANY) {
                        return false;
                    }
                } else {
                    return true;
                }
            } else if (stmt_has_timing_control(s.get())) {
                return true;
            }
        }
        return false;
    }
    if (auto if_stmt = dynamic_cast<const IfStatementNode*>(stmt)) {
        for (const auto& s : if_stmt->then_branch) if (stmt_has_timing_control(s.get())) return true;
        for (const auto& s : if_stmt->else_branch) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    if (auto for_stmt = dynamic_cast<const ForStatementNode*>(stmt)) {
        for (const auto& s : for_stmt->body) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    if (auto rep_stmt = dynamic_cast<const RepeatStatementNode*>(stmt)) {
        for (const auto& s : rep_stmt->body) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    if (auto wh_stmt = dynamic_cast<const WhileStatementNode*>(stmt)) {
        for (const auto& s : wh_stmt->body) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    if (auto do_stmt = dynamic_cast<const DoWhileStatementNode*>(stmt)) {
        for (const auto& s : do_stmt->body) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    if (auto for_stmt = dynamic_cast<const ForeverStatementNode*>(stmt)) {
        for (const auto& s : for_stmt->body) if (stmt_has_timing_control(s.get())) return true;
        return false;
    }
    return false;
}

inline int64_t eval_const_signed_val(uint64_t raw_val) {
    if ((raw_val & 0xFFFFFFFF00000000ULL) == 0 && (raw_val & 0x80000000ULL)) {
        return (int64_t)(int32_t)raw_val;
    }
    return (int64_t)raw_val;
}

uint32_t resolve_type_width(const std::string& type_name);

void elaborate_module_timing_checks(
    ElaborationResult& result,
    ModuleNode* mod,
    const std::string& scope,
    const std::function<uint64_t(ExpressionNode*)>& eval_const
);

void elaborate_module_sva(
    ElaborationResult& result,
    ModuleNode* mod,
    const std::string& scope
);

void elaborate_generate_sva(
    ElaborationResult& result,
    GenerateBlock* blk,
    ModuleNode* current_module,
    const std::string& current_scope
);
