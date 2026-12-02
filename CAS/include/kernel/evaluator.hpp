#pragma once
#include "../frontend/ast_stmt.hpp"
#include "netlist.hpp"
#include "expr_evaluator.hpp"
#include <string>

class Engine;
struct BoundProcess;
struct GateInstance;

class Evaluator {
private:
    Engine& engine;
    ExprEvaluator expr_eval;
    BoundProcess* current_bp = nullptr;

    bool exec_control_flow_stmt(StatementNode* stmt, BoundProcess& bp);
    bool exec_oop_and_container_stmt(StatementNode* stmt, BoundProcess& bp);
    bool exec_system_task_stmt(StatementNode* stmt, BoundProcess& bp);
    bool exec_assignment_stmt(StatementNode* stmt, BoundProcess& bp);
    bool exec_mem_proc_assign_stmt(StatementNode* stmt, BoundProcess& bp);
    bool exec_blocking_assign_stmt(BlockingAssignNode* assign, BoundProcess& bp);
    void exec_blocking_assign_net_target(BlockingAssignNode* assign, BoundProcess& bp,
                                         const std::string& target_name,
                                         const std::string& base_var,
                                         const std::string& member_name,
                                         const LogicVal& rhs_val);

public:
    explicit Evaluator(Engine& eng);

    void set_current_process(BoundProcess* bp);
    BoundProcess* get_current_process() const { return current_bp; }
    ExprEvaluator& get_expr_eval() { return expr_eval; }
    bool has_returned(const BoundProcess& bp) const;

    void set_current_this(ClassObject* obj) { expr_eval.set_current_this(obj); }
    ClassObject* get_current_this() const { return expr_eval.get_current_this(); }

    LogicVal read_slice(const NetSliceRef& ref);
    void write_slice(const NetSliceRef& ref, const LogicVal& val);
    void write_variable(const std::string& var_name, const LogicVal& val, BoundProcess& bp);
    LogicVal pack_tagged_union_if_needed(const LogicVal& rhs_val, const std::string& target_type, const std::string& target_name, uint32_t target_width, const std::string& scope);
    void execute_fast_assignments(BoundProcess& bp);
    LogicVal eval_expr(ExpressionNode* expr, const std::string& scope);
    LogicVal eval_gate(const GateInstance& g);
    void execute_statement(StatementNode* stmt, BoundProcess& bp);
    void execute_randsequence(RandSequenceStatementNode* rseq, BoundProcess& bp);
    void execute_streaming_assign(StreamingConcatNode* slhs, ExpressionNode* rhs, BoundProcess& bp, bool is_nba);
    void check_monitor();
    void report_rt_violation(const std::string& file, int line, const char* msg);
    std::vector<size_t> get_connected_nets(size_t start_id);
};
