#pragma once
#include "../frontend/ast_expr.hpp"
#include "../common/sva_types.hpp"
#include "../common/struct_types.hpp"
#include "netlist.hpp"
#include "execution_context.hpp"
#include <string>
#include <deque>
#include <map>

class Engine;
struct BoundProcess;
struct FunctionNode;
struct DpiImportNode;

class ExprEvaluator {
private:
    Engine& engine;
    ExecutionContext context;
    BoundProcess* current_bp = nullptr;
    ClassObject* current_this = nullptr;
    const ClassNode* current_class_def = nullptr;
    std::string current_class_type = "";
    const std::vector<LogicVal>* preponed_override = nullptr;
    const std::deque<std::vector<LogicVal>>* current_clock_history = nullptr;
    std::map<std::string, LogicVal>* current_sva_local_vars = nullptr;
    std::vector<PendingSubroutineCall>* pending_subroutines = nullptr;

    LogicVal eval_member_or_access(ExpressionNode* expr, const std::string& scope, bool& handled);
    LogicVal eval_method_or_call(ExpressionNode* expr, const std::string& scope, bool& handled);
    LogicVal eval_sys_or_query(ExpressionNode* expr, const std::string& scope, bool& handled);
    LogicVal eval_cast_or_op(ExpressionNode* expr, const std::string& scope, bool& handled);

public:
    explicit ExprEvaluator(Engine& eng);

    std::vector<int64_t> queue_dollar_stack;

    void set_pending_subroutines(std::vector<PendingSubroutineCall>* p) { pending_subroutines = p; }
    std::vector<PendingSubroutineCall>* get_pending_subroutines() const { return pending_subroutines; }

    void set_sva_local_vars(std::map<std::string, LogicVal>* vars) { current_sva_local_vars = vars; }
    std::map<std::string, LogicVal>* get_sva_local_vars() const { return current_sva_local_vars; }

    void set_preponed_override(const std::vector<LogicVal>* po) { preponed_override = po; }
    const std::vector<LogicVal>* get_preponed_override() const { return preponed_override; }

    void set_current_clock_history(const std::deque<std::vector<LogicVal>>* hist) { current_clock_history = hist; }
    const std::deque<std::vector<LogicVal>>* get_current_clock_history() const { return current_clock_history; }

    void set_current_process(BoundProcess* bp) { current_bp = bp; }
    BoundProcess* get_current_process() const { return current_bp; }
    ExecutionContext& get_context() { return context; }
    const ExecutionContext& get_context() const { return context; }

    void set_current_this(ClassObject* obj) {
        current_this = obj;
        if (obj && obj->class_def) {
            current_class_def = obj->class_def;
            current_class_type = obj->class_type_name;
        } else if (!obj) {
            current_class_def = nullptr;
            current_class_type = "";
        }
    }
    ClassObject* get_current_this() const { return current_this; }
    void set_current_class_def(const ClassNode* cd) { current_class_def = cd; }
    void set_current_class_type(const std::string& ct) { current_class_type = ct; }
    const std::string& get_current_class_type() const { return current_class_type; }
    const ClassNode* get_current_class_def() const {
        if (current_class_def) return current_class_def;
        if (current_this && current_this->class_def) return current_this->class_def;
        return nullptr;
    }

    LogicVal eval(ExpressionNode* expr, const std::string& scope);
    LogicVal eval_number(NumberNode* num, const std::string& scope);
    LogicVal eval_identifier(IdentifierNode* ident, const std::string& scope);
    LogicVal eval_binary_op_node(BinaryOpNode* bin, const std::string& scope);
    LogicVal eval_concat(ConcatNode* cat, const std::string& scope);
    LogicVal eval_replicate(ReplicateNode* rep, const std::string& scope);
    LogicVal eval_index_select(IndexSelectNode* idx_node, const std::string& scope);
    LogicVal writeback_lvalue(ExpressionNode* target, const LogicVal& val, const std::string& scope);
    LogicVal eval_binary_op(const std::string& op, const LogicVal& l, const LogicVal& r);
    LogicVal eval_sampled_func(SysSampledFuncNode* func, const std::string& scope);
    LogicVal eval_dpi_call(DpiImportNode* dpi, const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope);
    LogicVal eval_dpi_call(DpiImportNode* dpi, const std::vector<LogicVal>& evaluated_args, const std::string& scope = "");
    bool eval_function(const std::string& func_name, const std::vector<LogicVal>& arg_vals, LogicVal& result_out, const std::vector<ExpressionNode*>& caller_exprs = {});
    bool eval_class_method(ClassObject* obj, FunctionNode* fn, const std::vector<LogicVal>& arg_vals, LogicVal& result_out);
    bool eval_static_class_method(const std::string& class_type, FunctionNode* fn, const std::vector<LogicVal>& arg_vals, LogicVal& result_out, const std::vector<std::unique_ptr<ExpressionNode>>* actual_args = nullptr, const std::string& caller_scope = "");

    LogicVal eval_streaming_concat(StreamingConcatNode* sc, const std::string& scope);
    std::string resolve_canonical_type(ExpressionNode* target_expr, const std::string& explicit_type_str, const std::string& scope, const std::string& context_name);
    LogicVal eval_typename(TypeNameNode* tn, const std::string& scope);
    LogicVal eval_typeop(TypeOpNode* ton, const std::string& scope);
    LogicVal eval_vector_intrinsic(VectorIntrinsicNode* vin, const std::string& scope);
    LogicVal eval_clog2(Clog2Node* clog, const std::string& scope);
    LogicVal eval_countbits(CountBitsNode* node, const std::string& scope);
    LogicVal eval_array_dimension_query(ArrayDimensionQueryNode* node, const std::string& scope);
    LogicVal eval_array_bound_query(ArrayBoundQueryNode* node, const std::string& scope);
    LogicVal eval_sformatf(SFormatfNode* node, const std::string& scope);
    static std::string format_systemverilog_string(const std::string& fmt, const std::vector<LogicVal>& args, uint64_t sim_time);
    int scan_core(const std::string& input, const std::string& fmt,
                  const std::vector<std::unique_ptr<ExpressionNode>>& args,
                  size_t arg_start, const std::string& scope, size_t& consumed_in);
    int eval_sscanf(const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope);
    int eval_fscanf(const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope);
    bool get_stream_bits(ExpressionNode* expr, const std::string& scope, std::vector<std::pair<bool, bool>>& out_bits);

    const PackedStructType* find_struct_type(const std::string& type_name, const std::string& scope) const;
    const PackedStructType* find_struct_type_by_member(const std::string& type_name, const std::string& member_name, uint32_t width, const std::string& scope) const;
    const PackedStructType* infer_struct_for_pattern(UnpackedConcatNode* ucat, const std::string& scope) const;
    LogicVal eval_struct_pattern(UnpackedConcatNode* ucat, const PackedStructType& st, const std::string& scope);

    bool get_array_elements(const std::string& var_name, const std::string& scope, std::vector<LogicVal>& out_elements, uint32_t& out_elem_width, bool& out_is_signed);
    std::vector<LogicVal> eval_array_expr(ExpressionNode* expr, const std::string& scope);
    LogicVal eval_array_reduction(const std::string& method, const std::vector<LogicVal>& elements, uint32_t elem_width, bool is_signed, ExpressionNode* with_expr, const std::string& iter_name, const std::string& scope);
    std::vector<LogicVal> eval_array_locator(const std::string& method, const std::vector<LogicVal>& elements, uint32_t elem_width, bool is_signed, ExpressionNode* with_expr, const std::string& iter_name, const std::string& scope);
};
