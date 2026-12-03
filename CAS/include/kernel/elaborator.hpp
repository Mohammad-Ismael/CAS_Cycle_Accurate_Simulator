#pragma once
#include "../frontend/ast_module.hpp"
#include "../common/sva_types.hpp"
#include "netlist.hpp"
#include "execution_context.hpp"
#include "bytecode.hpp"
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <iostream>

struct ClassObject;

struct GateInstance {
    GateType type;
    std::string scope;
    NetSliceRef out_target;
    std::vector<ExpressionNode*> in_exprs;
    std::string udp_name = "";
    std::string instance_name = "";
};

struct ContinuousAssignBinding {
    std::string scope;
    NetSliceRef target;
    ExpressionNode* rhs;
};

struct ContinuousAssignDriver {
    bool is_gate = false;
    size_t gate_idx = 0;
    std::string scope = "";
    ExpressionNode* rhs = nullptr;
};

struct ResolvedContinuousAssign {
    NetSliceRef target;
    std::vector<ContinuousAssignDriver> drivers;
    CompiledExpr compiled_expr;
};

struct MemoryArray {
    std::string name;
    uint32_t word_width = 32;
    uint32_t depth = 0;
    int64_t start_idx = 0;
    int64_t end_idx = 0;
    bool is_descending = false;
    bool is_real = false;
    std::vector<LogicVal> words;
    std::vector<ArrayDimInfo> dimensions;
    uint32_t unpacked_dims_count = 0;
    int64_t orig_left = 0;
    int64_t orig_right = 0;
    int64_t packed_lsb = 0;
    uint64_t change_counter = 1;

    MemoryArray() : word_width(32), depth(0), start_idx(0), end_idx(0), is_descending(false), is_real(false), orig_left(0), orig_right(0), packed_lsb(0) {}
    MemoryArray(std::string n, uint32_t w, uint32_t d, int64_t b1 = 0, int64_t b2 = 0)
        : name(std::move(n)), word_width(w), depth(d), orig_left(b1), orig_right(b2), packed_lsb(0) {
        if (b1 <= b2) {
            start_idx = b1;
            end_idx = b2;
            is_descending = false;
        } else {
            start_idx = b2;
            end_idx = b1;
            is_descending = true;
        }
        if (d > 10000000) {
            d = 1;
        }
        words = std::vector<LogicVal>(d, LogicVal::make_x(w));
    }

    bool is_valid_index(int64_t idx) const {
        if (unpacked_dims_count > 1) {
            return (idx >= 0 && idx < (int64_t)words.size());
        }
        return (idx >= start_idx && idx <= end_idx);
    }

    size_t to_word_offset(int64_t idx) const {
        if (unpacked_dims_count > 1) {
            return (size_t)idx;
        }
        if (is_descending) {
            return (size_t)(end_idx - idx);
        } else {
            return (size_t)(idx - start_idx);
        }
    }

    LogicVal get_word(int64_t idx) const {
        if (!is_valid_index(idx)) {
            if (is_real) return LogicVal(0.0);
            return LogicVal::make_x(word_width);
        }
        size_t off = to_word_offset(idx);
        if (off < words.size()) return words[off];
        if (is_real) return LogicVal(0.0);
        return LogicVal::make_x(word_width);
    }

    void set_word(int64_t idx, const LogicVal& val) {
        if (!is_valid_index(idx)) return;
        size_t off = to_word_offset(idx);
        if (off < words.size()) {
            words[off] = val;
            change_counter++;
        }
    }

    LogicVal get_raw_word(size_t off) const {
        if (off < words.size()) return words[off];
        if (is_real) return LogicVal(0.0);
        return LogicVal::make_x(word_width);
    }

    void set_raw_word(size_t off, const LogicVal& val) {
        if (off < words.size()) {
            words[off] = val;
            change_counter++;
        }
    }
};

struct EventWaitTarget {
    bool active = false;
    EdgeType edge = EdgeType::LEVEL;
    std::string signal_name;
    size_t net_id = 0;
    uint64_t initial_change_counter = 0;
    LocalVar* target_local = nullptr;
    uint64_t initial_local_cc = 0;
};

struct TaskActivationFrame {
    std::string task_name;
    TaskNode* task_node = nullptr;
    size_t pc = 0;
    std::vector<StatementNode*> flattened_body;
    ScopeFrame local_frame;
    std::vector<std::pair<std::string, std::string>> output_bindings;
    ClassObject* this_obj = nullptr;
    bool returned = false;
    bool is_looping = false;
    size_t loop_start_pc = 0;
    std::string caller_scope;

    TaskActivationFrame(std::string name, TaskNode* node, ClassObject* obj = nullptr)
        : task_name(std::move(name)), task_node(node), local_frame(task_name), this_obj(obj) {}
};

struct ForkBarrier {
    bool active = false;
    bool in_fork_setup = false;
    JoinType join_type = JoinType::JOIN;
    size_t total_children = 0;
    size_t completed_children = 0;
    std::vector<size_t> child_pids;
};

struct FastNetAssign {
    uint32_t dst_net_id = UINT32_MAX;
    uint32_t src_net_id = UINT32_MAX;
    bool is_nba = true;
};

struct BoundProcess {
    std::string scope;
    ProcessNode* proc = nullptr;
    size_t pc = 0;
    bool completed = false;
    bool is_reactive = false;
    bool is_program_process = false;
    EventWaitTarget wait_target;
    bool is_looping = false;
    size_t loop_start_pc = 0;
    bool fired_in_time_slot = false;
    bool loop_break = false;
    bool loop_continue = false;
    std::string disabled_block;
    std::vector<std::string> named_blocks;
    std::vector<std::string> active_wildcard_imports;
    std::unordered_map<std::string, std::pair<std::string, std::string>> active_explicit_imports;
    std::vector<std::string> module_wildcard_imports;
    std::unordered_map<std::string, std::pair<std::string, std::string>> module_explicit_imports;
    std::vector<TaskActivationFrame> call_stack;
    size_t base_call_stack_depth = 0;
    ExecutionContext local_ctx;

    size_t parent_pid = (size_t)-1;
    ForkBarrier fork_barrier;
    std::vector<StatementNode*> dynamic_statements;
    bool is_delayed = false;
    std::vector<size_t> active_children;
    bool is_waiting_fork = false;
    size_t waiting_event_id = (size_t)-1;

    bool is_waiting_cycle = false;
    size_t cycle_delay_count = 0;
    size_t clocking_block_id = (size_t)-1;

    size_t pid = (size_t)-1;
    bool is_waiting_sync = false;
    uint64_t cached_time_unit_fs = 0;
    double cached_delay_scale = 1.0;

    std::vector<FastNetAssign> fast_assignments;
    bool is_pure_fast_proc = false;

    CompiledExpr compiled_body;
    bool is_bytecode_compiled = false;
    std::vector<uint32_t> comb_target_nets;
    std::vector<uint32_t> comb_written_nets;

    bool is_native_seq = false;
    bool is_native_seq_ext = false;

    BoundProcess() = default;
    BoundProcess(std::string s, ProcessNode* p, size_t pc_val = 0, bool comp = false)
        : scope(std::move(s)), proc(p), pc(pc_val), completed(comp) {}
};

struct SimpleTypeInfo {
    std::string name;
    std::string base_type;
    uint32_t width = 1;
    bool is_signed = false;
};

struct UnpackedArrayTypeInfo {
    std::string name;
    std::string elem_type = "logic";
    uint32_t elem_width = 8;
    bool elem_signed = false;
    uint32_t array_size = 1;
    int64_t start_idx = 0;
    int64_t end_idx = 0;
    uint32_t total_bit_width() const { return elem_width * array_size; }
};

struct ElaborationResult {
    std::vector<Net> netlist;
    std::unordered_map<std::string, size_t> net_map;
    std::vector<SliceBinding> slice_bindings;
    std::vector<MemoryBinding> memory_bindings;
    std::vector<MemoryContinuousAssign> memory_continuous_assigns;
    std::vector<std::unique_ptr<ProcessNode>> generated_processes;
    std::vector<std::unique_ptr<ContinuousAssignNode>> generated_continuous_assigns;
    std::vector<ContinuousAssignBinding> continuous_assigns;
    std::vector<GateInstance> gates;
    std::unordered_map<std::string, MemoryArray> memory_map;
    std::unordered_map<std::string, QueueObject> queue_map;
    std::unordered_map<std::string, DynamicArrayObject> dynamic_array_map;
    std::unordered_map<std::string, AssociativeArrayObject> assoc_array_map;
    std::unordered_map<std::string, TaskNode*> task_map;
    std::unordered_map<std::string, FunctionNode*> function_map;
    std::unordered_map<std::string, uint64_t> param_map;
    std::unordered_map<std::string, LogicVal> param_val_map;
    std::vector<BoundProcess> processes;
    std::vector<NamedEvent> named_events;
    std::unordered_map<std::string, size_t> named_event_map;
    std::unordered_map<std::string, EnumType> enum_types;
    std::unordered_map<std::string, std::string> var_to_enum_type;
    std::unordered_map<std::string, LogicVal> enum_constant_map;
    std::unordered_map<std::string, PackedStructType> struct_types;
    std::unordered_map<std::string, std::string> var_to_struct_type;
    std::unordered_map<std::string, SimpleTypeInfo> simple_types;
    std::unordered_map<std::string, UnpackedArrayTypeInfo> unpacked_array_types;
    std::unordered_map<std::string, std::string> interface_port_map;
    std::unordered_map<std::string, std::string> modport_binding_map;
    std::unordered_set<std::string> interface_instances;
    std::vector<ClockingBlockInstance> clocking_blocks;
    std::unordered_map<std::string, size_t> clocking_block_map;
    std::unordered_map<std::string, size_t> default_clocking_map;
    std::unordered_map<std::string, const ClassNode*> class_defs;
    std::unordered_set<std::string> class_handle_names;
    std::unordered_map<std::string, std::string> var_to_class_type;
    std::vector<std::pair<size_t, std::string>> initial_class_handles;
    std::unordered_map<std::string, const CovergroupNode*> covergroup_defs;
    std::unordered_set<std::string> covergroup_handle_names;
    std::unordered_map<std::string, std::string> var_to_covergroup_type;
    std::unordered_map<std::string, std::pair<std::string, std::string>> timescale_map;
    uint64_t global_prec_fs = 1000000ULL;
    std::unordered_set<std::string> scopes_with_timeunit;
    std::vector<SvaAssertionInstance> sva_assertions;
    std::unordered_map<std::string, std::shared_ptr<PropertyNode>> property_defs;
    std::unordered_map<std::string, std::shared_ptr<SequenceNode>> sequence_defs;
    std::unordered_set<std::string> unbounded_params;
    std::unordered_set<std::string> assertion_names;
    std::unordered_set<std::string> property_names;
    std::unordered_set<std::string> sequence_names;
    std::unordered_set<std::string> sva_local_var_names;
    std::unordered_map<std::string, DpiImportNode*> dpi_import_map;
    std::unordered_map<std::string, DpiExportNode*> dpi_export_map;
    std::unordered_set<std::string> chandle_names;
    std::unordered_set<std::string> open_array_names;
    std::unordered_set<std::string> semaphore_handle_names;
    std::unordered_set<std::string> mailbox_handle_names;
    std::unordered_set<std::string> virtual_interface_names;
    std::unordered_set<std::string> string_net_names;
    std::vector<ModulePathDelay> module_path_delays;
    std::vector<RuntimeTimingCheck> timing_checks;
    std::unordered_map<std::string, VariableDimMetadata> var_dimensions;
    std::vector<size_t> canonical_net_map;
    std::vector<std::vector<size_t>> alias_members;
    std::unordered_set<size_t> comb_target_net_ids;
    std::unordered_map<std::string, size_t> scope_cu_id;
    std::string top_scope;
};

class Elaborator {
private:
    ElaborationResult result;

    struct NetAliasPair {
        size_t net_id1;
        size_t net_id2;
        std::string file;
        size_t line;
        NetAliasPair(size_t id1 = 0, size_t id2 = 0, std::string f = "", size_t l = 0)
            : net_id1(id1), net_id2(id2), file(std::move(f)), line(l) {}
    };
    std::vector<NetAliasPair> alias_pairs;

    size_t get_or_create_net(const std::string& scoped_name, uint32_t width, bool is_signed = false, NetKind kind = NetKind::WIRE);
    uint64_t eval_const_expr(ExpressionNode* expr, const std::string& scope,
                             const std::unordered_map<std::string, uint64_t>* local_env = nullptr,
                             const std::unordered_map<std::string, bool>* local_signed = nullptr,
                             const std::unordered_map<std::string, uint32_t>* local_width = nullptr);
    uint64_t eval_bits(ExpressionNode* expr, const std::string& scope);
    uint32_t deduce_expr_width(ExpressionNode* expr, const std::string& scope);
    NetSliceRef resolve_slice_ref(ExpressionNode* expr, const std::string& scope);
    std::string resolve_scoped_name(const std::string& scope, const std::string& name) const;
    size_t get_net_id(const std::string& scope, const std::string& name) const;
    size_t resolve_target_net_id(const std::string& target, const std::string& scope) const;

    void elaborate_module(ModuleNode* mod, const std::string& scope,
                          const std::unordered_map<std::string, ModuleNode*>& module_defs,
                          const std::vector<ParamOverride>* overrides = nullptr,
                          const std::string& parent_scope = "",
                          std::ostream* debug_out = nullptr);

    uint32_t get_type_width(const std::string& tname, const std::string& sc) const;
    void elaborate_module_params_and_types(ModuleNode* mod, const std::string& scope,
                                           const std::vector<ParamOverride>* overrides,
                                           const std::string& parent_scope,
                                           std::ostream* debug_out);
    void elaborate_module_ports_and_nets(ModuleNode* mod, const std::string& scope,
                                         const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                         const std::string& parent_scope,
                                         std::ostream* debug_out);
    void elaborate_module_procs(ModuleNode* mod, const std::string& scope,
                                const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                std::ostream* debug_out);
    void elaborate_packages_and_classes(std::vector<std::unique_ptr<ModuleNode>>& modules, std::ostream* debug_out);

    void elaborate_instantiation_node(InstantiationNode* inst, const std::string& scope,
                                     const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                     std::ostream* debug_out);

    void unroll_generate_node(ASTNode* node,
                              const std::string& scope,
                              const std::string& parent_gname,
                              int64_t parent_gval,
                              bool has_parent_gvar,
                              std::ostream* debug_out);

    void unroll_generate_block(GenerateBlock* blk,
                               const std::string& current_scope,
                               const std::string& parent_scope,
                               const std::string& gname,
                               int64_t gval,
                               bool has_genvar,
                               std::ostream* debug_out);

    const std::unordered_map<std::string, ModuleNode*>* current_module_defs = nullptr;
    ModuleNode* current_module = nullptr;
    ConfigNode* active_config = nullptr;
    std::vector<std::pair<std::string, int64_t>> active_genvars;
    std::unordered_map<std::string, int64_t> get_effective_genvars() const {
        std::unordered_map<std::string, int64_t> eff;
        for (const auto& gv : active_genvars) {
            eff[gv.first] = gv.second;
        }
        return eff;
    }
    std::unordered_map<std::string, std::string> active_instance_cell_map;
    std::unordered_map<std::string, std::string> active_cell_rebind_map;
    std::unordered_set<std::string> valid_instance_paths;
    std::unordered_map<std::string, std::unordered_map<std::string, uint64_t>> defparam_overrides;
    std::unordered_map<std::string, std::unordered_map<std::string, LogicVal>> defparam_val_overrides;
    std::string resolve_type_in_elaboration(const TypeOpNode* ton, const std::string& scope);
    const PackedStructType* find_struct_type(const std::string& type_name, const std::string& scope) const;
    bool resolve_struct_member_slice(size_t net_id, const std::string& member_name, const std::string& scope, uint32_t& out_offset, uint32_t& out_width, int64_t& out_lsb, uint32_t* out_elem_width = nullptr, int64_t* out_outer_low = nullptr) const;
    bool resolve_struct_member_slice(size_t net_id, const std::string& member_name, const std::string& scope, uint32_t& out_offset, uint32_t& out_width) const {
        int64_t dummy_lsb = 0;
        return resolve_struct_member_slice(net_id, member_name, scope, out_offset, out_width, dummy_lsb);
    }

public:
    std::unordered_map<std::string, LogicVal> top_param_overrides;
    LogicVal eval_const_logic_val(ExpressionNode* expr, const std::string& scope, const std::string& target_type_name = "",
                                    const std::unordered_map<std::string, uint64_t>* local_env = nullptr);
    Elaborator() = default;

    ElaborationResult elaborate(std::vector<std::unique_ptr<ModuleNode>>& modules,
                                const std::string& top_module_name = "",
                                std::ostream* debug_out = nullptr);
};