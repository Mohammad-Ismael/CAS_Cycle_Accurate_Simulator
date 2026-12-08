#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include <map>
#include <deque>
#include <unordered_map>
#include "kernel/netlist.hpp"
#include "kernel/evaluator.hpp"
#include "kernel/bytecode.hpp"
#include "kernel/native_jit.hpp"
#include "kernel/llvm_jit.hpp"
#include "kernel/time_wheel.hpp"
#include "kernel/memory_fastpath.hpp"
#include "tracer/vcd_dumper.hpp"

class Engine;

struct NBAUpdate {
    size_t net_id;
    LogicVal val;
    uint32_t offset = 0;
    uint32_t slice_width = 0;
    bool is_slice = false;
};

struct NBAMemUpdate {
    std::string mem_scoped_name;
    int64_t addr;
    LogicVal val;
    uint32_t offset = 0;
    uint32_t slice_width = 0;
    bool is_slice = false;
    MemoryArray* mem_ptr = nullptr;
};

struct DelayedBlockingAssign {
    size_t pid;
    std::string target_name;
    std::string scope;
    LogicVal val;
};

struct SvaClockEdgeHistory {
    uint64_t last_recorded_time = (uint64_t)-1;
    std::deque<std::vector<LogicVal>> snapshots;
};

struct IntraEventNbaItem {
    size_t net_id;
    LogicVal val;
    EdgeType edge;
    size_t trigger_net_id;
    uint64_t reg_time;
    uint32_t offset = 0;
    uint32_t slice_width = 0;
    bool is_slice = false;
};

struct IntraEventBlockingItem {
    size_t pid;
    std::string target_name;
    std::string scope;
    LogicVal val;
    EdgeType edge;
    size_t trigger_net_id;
    uint64_t reg_time;
};

struct NBAEventItem {
    size_t event_id;
};

struct PendingSpecifyNetEvent {
    size_t net_id;
    LogicVal new_val;
    uint64_t target_time;
};

class StratifiedScheduler {
    friend class Evaluator;
    struct ProcessContextGuard;
private:
    Engine& engine;
    TimeWheel time_wheel;

    std::vector<NBAUpdate> nba_queue;
    std::vector<NBAMemUpdate> nba_mem_queue;

    std::map<uint64_t, std::vector<NBAUpdate>> delayed_nba_queue;
    std::map<uint64_t, std::vector<NBAMemUpdate>> delayed_nba_mem_queue;
    std::map<uint64_t, std::vector<DelayedBlockingAssign>> delayed_blocking_queue;
    std::unordered_map<size_t, PendingSpecifyNetEvent> pending_specify_events;
    std::vector<IntraEventNbaItem> intra_event_nba_queue;
    std::vector<IntraEventBlockingItem> intra_event_blocking_queue;

    bool trigger_intra_event_nbas();
    bool trigger_intra_event_blocking();
    void evaluate_clocking_blocks();
    void evaluate_covergroup_events();
    void capture_preponed_samples();
    bool evaluate_sva_assertions();
    std::vector<LogicVal> preponed_net_values;
    std::vector<uint32_t> preponed_watched_nets;
    bool sva_needs_clock_history = false;
    std::map<uint64_t, std::vector<LogicVal>> net_time_history;
    LogicVal get_historical_net_value(size_t net_id, uint64_t sample_time) const;
    std::unordered_map<size_t, SvaClockEdgeHistory> sva_clock_history;
    std::vector<size_t> sva_cached_rst_nid;
    bool sva_rst_cache_ready = false;
    std::vector<uint32_t> sva_clock_nets;

    uint64_t current_sim_time = 0;
    bool simulation_active = true;
    bool has_sequential_processes = false;
    bool topo_ran_once = false;

    struct SequentialProcessInfo {
        uint32_t pid;
        bool has_delay = false;
        struct SensInfo {
            size_t net_id;
            size_t canon_id;
            EdgeType edge;
        };
        std::vector<SensInfo> sensitivities;
    };
    std::vector<SequentialProcessInfo> sequential_processes_info;
    std::vector<uint32_t> seq_sens_nets;
    struct SeqSensNetEntry {
        uint32_t net_id;
        std::vector<uint32_t> posedge_procs;
        std::vector<uint32_t> negedge_procs;
        std::vector<uint32_t> level_procs;
    };
    std::vector<SeqSensNetEntry> seq_sens_net_entries;
    std::vector<uint32_t> seq_proc_epoch;
    uint32_t seq_eval_epoch = 0;
    std::vector<uint32_t> seq_triggered_indices;
    std::vector<uint32_t> native_seq_pids;
    std::vector<size_t> seq_fallback_indices;
    bool seq_fallback_indices_ready = false;
    std::vector<void*> seq_bp_ptrs;

    size_t delta_cycles_count = 0;
    size_t nba_commits_count = 0;

    bool execute_bytecode_2state_64(const CompiledExpr& expr, uint64_t& out_val);
    LogicVal execute_bytecode_logicval(const CompiledExpr& expr);
    bool execute_process_bytecode_2state_64(BoundProcess& bp);
    void execute_process_bytecode_logicval(BoundProcess& bp);
    void execute_comb_proc_bytecode(BoundProcess& bp);
    bool evaluate_timing_checks();
    bool evaluate_sequential_blocks(uint32_t triggered_net_id = UINT32_MAX, EdgeType edge = EdgeType::LEVEL);
    bool commit_nba_updates();
    void execute_time_slot_delta_loop();
    bool resume_waiting_processes(bool for_reactive = false);
    void check_program_completion();
    std::vector<uint32_t> due_reactive_pids;
    std::vector<uint32_t> pending_event_active_pids;
    void transfer_due_delayed_updates(uint64_t target_time);
    void invoke_task(BoundProcess& bp, TaskCallNode* tcall);
    void write_task_output(BoundProcess& bp, const std::string& actual_name, const LogicVal& val);
    void invoke_fork(size_t pid, ForkStatementNode* fork_stmt);
    bool has_active_descendants(size_t pid);
    void disable_fork(size_t caller_pid);
    void terminate_process_tree(size_t target_pid);
    std::vector<NBAEventItem> nba_event_queue;
    void trigger_named_event(const std::string& ev_name, const std::string& scope, bool is_nonblocking);
    void trigger_named_event_id(size_t ev_id);

    std::vector<uint32_t> dirty_rcas;
    std::vector<uint8_t> rca_enqueued;

    std::vector<uint32_t> dirty_comb_procs;
    std::vector<uint8_t> comb_proc_enqueued;
    uint32_t current_running_comb_proc = UINT32_MAX;
    std::unordered_map<uint32_t, std::vector<std::string>> pending_comb_rt_violations;
    struct CombProcTargetSave {
        size_t net_id = 0;
        uint64_t aval = 0;
        uint64_t bval = 0;
        uint32_t width = 0;
        LogicVal wide_old;
    };
    std::vector<CombProcTargetSave> comb_proc_target_saves;
    std::vector<CombProcTargetSave> comb_proc_target_saves_scratch;
    size_t comb_proc_target_saves_len = 0;
    std::vector<uint32_t> current_slice_batch_scratch;
    std::vector<uint32_t> comb_proc_saved_gen;
    uint32_t comb_proc_save_gen = 1;
    bool skip_sync_in_flush = false;
    bool in_cas_ast_exec_stmt = false;
    std::vector<size_t> cas_exec_dirty_nets;
    std::vector<uint32_t> cas_exec_dirty_gen;
    uint32_t cas_exec_gen = 1;
    std::vector<uint32_t> current_rca_batch_scratch;
    std::vector<uint32_t> current_comb_batch_scratch;
    void flush_comb_proc_target_saves();

    std::vector<uint32_t> dirty_slice_bindings;
    std::vector<uint8_t> slice_binding_enqueued;
    struct SliceBindMeta {
        uint32_t src_cid = 0;
        uint32_t dst_cid = 0;
        uint8_t flags = 0; // 1: dst_2state, 2: non_vec, 4: has_mult, 8: has_proc_assign
    };
    std::vector<SliceBindMeta> slice_bind_meta;
    std::vector<std::vector<uint32_t>> net_to_slice_bindings;
    std::vector<uint8_t> net_has_rca_driver;
    std::vector<uint8_t> net_slice_drive_count;
    void enqueue_slice_binding(uint32_t slice_idx);

    std::vector<uint32_t> dirty_mcas;
    std::vector<uint8_t> mca_enqueued;
    void enqueue_mca(uint32_t mca_idx);

    struct CombDirtyItem {
        uint8_t kind = 0; // 0 = slice_binding, 1 = rca, 2 = comb_proc
        uint32_t idx = 0;
    };
    std::vector<uint32_t> rca_comb_level;
    std::vector<uint32_t> slice_comb_level;
    std::vector<uint32_t> proc_comb_level;
    uint32_t max_comb_level = 0;
    uint32_t min_dirty_comb_level = UINT32_MAX;
    uint32_t current_eval_comb_level = UINT32_MAX;
    std::vector<std::vector<CombDirtyItem>> level_dirty_comb;
    void compute_comb_levels();
    bool eval_single_slice_binding(uint32_t s_idx);
    void eval_single_rca(uint32_t rca_idx);
    void eval_single_comb_proc(uint32_t pid);

public:
    void propagate_comb();
    explicit StratifiedScheduler(Engine& eng);
    void notify_parent_child_completed(size_t child_pid);

    NativeDispatchTable native_dispatch;
    LlvmDispatchTable llvm_dispatch;
    cas::MemoryFastPath memory_fastpath;
    std::vector<uint64_t> native_nets_u64;
    std::vector<uint64_t> native_nets_bval;
    std::vector<uint64_t> native_nets_next;
    std::vector<uint64_t> native_nets_bval_next;
    std::vector<uint64_t> native_wide_aval;
    std::vector<uint64_t> native_wide_bval;
    std::vector<uint64_t> native_wide_aval_next;
    std::vector<uint64_t> native_wide_bval_next;
    std::vector<uint32_t> native_wide_slot;
    size_t num_wide_nets = 0;
    std::vector<uint8_t> native_modified_mask;
    std::vector<uint8_t> native_bval_mask;
    std::vector<uint32_t> dirty_native_nets; // fast list of modified net IDs
    std::vector<uint32_t> native_clk_net_ids;
    std::vector<uint32_t> native_seq_dst_nets;
    std::vector<uint32_t> native_seq_src_nets;
    std::vector<uint32_t> topo_src_nets;
    std::vector<uint32_t> topo_rca_list;
    std::vector<std::vector<uint32_t>> topo_src_to_rcas;
    bool topo_rca_all_srcs_built = false;
    bool collect_topo_xz_dirty_rcas(bool topo_ran = true);
    std::vector<uint32_t> xz_target_gen;
    std::vector<uint64_t> xz_src_last_cc;
    uint32_t xz_gen = 1;
    bool native_seq_fired_in_time_slot = false;

    struct TopoTargetRecord {
        uint32_t net_id;
        uint32_t canon_id;
        uint32_t width;
        bool is_signed;
    };
    std::vector<TopoTargetRecord> topological_target_records;
    std::vector<uint8_t> is_topological_rca;
    std::vector<TopoTargetRecord> fixpoint_target_records;
    std::vector<uint32_t> fixpoint_check_nets;
    std::vector<uint8_t> is_fixpoint_proc;
    std::vector<uint32_t> fixpoint_proc_to_idx;
    std::vector<uint8_t> fixpoint_modified_flags;
    std::vector<uint32_t> fixpoint_target_rec_idx;
    std::vector<uint32_t> fixpoint_mod_list;
    std::vector<uint64_t> fixpoint_prev_nets;
    std::vector<uint64_t> fixpoint_dirty_proc_mask;
    std::vector<uint64_t> fixpoint_deferred_proc_mask;

    void init_scheduler();
    void sync_all_native_nets();
    bool commit_native_clock_updates();
    void ast_write_net_u64(uint32_t net_id, uint64_t val);
    void bind_ast_runtime();
    static uint64_t cas_ast_eval_expr_u64(void* eng, void* expr_ptr, const char* scope_cstr, uint64_t* out_bval, uint32_t* out_w);
    static void cas_ast_write_net_u64(void* eng, uint32_t net_id, uint64_t val);
    static void cas_ast_write_net_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val);
    static void cas_ast_write_net_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval);
    static void cas_ast_exec_stmt(void* eng, void* stmt_ptr, void* bp_ptr);
    static void cas_ast_eval_rca(void* eng, void* rca_ptr);
    static void cas_ast_write_wide_fill(void* eng, uint32_t net_id, uint64_t fill_word);
    static void cas_ast_copy_wide_net(void* eng, uint32_t dst_id, uint32_t src_id);
    static void cas_ast_write_wide_words(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words);
    static uint64_t cas_ast_read_huge_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t* out_bval);
    static void cas_ast_write_huge_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words);
    static uint64_t cas_ast_read_mem_u64(void* eng, void* mem_ptr, int64_t idx, uint64_t* out_bval);
    static uint64_t cas_ast_read_mem_word(void* mem_ptr, int64_t idx, uint32_t word_idx, uint64_t* out_bval);
    static void cas_ast_write_mem_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val);
    static void cas_ast_write_mem_slice_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val);
    static void cas_ast_write_mem_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words);
    static void cas_ast_write_mem_slice_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words);
    static void cas_ast_copy_mem(void* eng, void* dst_mem, const char* dst_name, void* src_mem);
    static void cas_ast_fill_mem(void* eng, void* mem_ptr, const char* mem_name, uint64_t fill_word);
    static void cas_ast_copy_huge_slice(void* eng, uint32_t dst_id, uint32_t dst_lsb, uint32_t width, uint32_t src_id);
    static void cas_ast_nba_net_u64(void* eng, uint32_t net_id, uint64_t val);
    static void cas_ast_nba_net_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val);
    static void cas_ast_nba_net_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval);
    static void cas_ast_nba_wide_fill(void* eng, uint32_t net_id, uint64_t fill_word);
    static void cas_ast_nba_copy_wide_net(void* eng, uint32_t dst_id, uint32_t src_id);
    static void cas_ast_nba_wide_words(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words);
    static void cas_ast_nba_wide_words_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words);
    static void cas_ast_nba_mem_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val);
    static void cas_ast_nba_mem_slice_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val);
    static void cas_ast_nba_mem_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words);
    static void cas_ast_nba_mem_slice_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words);
    static void cas_ast_sync_fp_nets(void* eng, const uint64_t* nets, const uint32_t* nids, size_t count);
    static void cas_ast_copy_from_huge_slice(void* eng, uint32_t dst_id, uint32_t src_id, uint32_t src_lsb, uint32_t width);
    static bool cas_ast_enter_proc_ctx(void* eng, uint32_t pid);
    static void cas_ast_exit_proc_ctx(void* eng, uint32_t pid, bool swapped);
    static void cas_ast_set_local_u64(void* eng, const char* name, uint32_t width, uint64_t val, bool is_signed, const char* type_name);
    static uint64_t cas_ast_get_local_u64(void* eng, const char* name, uint64_t fallback, bool* out_xz);
    static void cas_ast_exec_proc(void* eng, void* bp_ptr);
    static void cas_ast_push_local_frame(void* eng);
    static void cas_ast_pop_local_frame(void* eng);
    static void sync_wide_words_inplace(Engine* engine, StratifiedScheduler& sched, size_t canon_id, size_t net_id, size_t w0, size_t nw_changed, const LogicVal& cv);

    void notify_net_changed(size_t net_id, const LogicVal* old_val = nullptr);
    void notify_mem_changed(const std::string& mem_scoped_name = "");
    void enqueue_rca(uint32_t rca_idx);
    void enqueue_comb_proc(uint32_t proc_id);

    std::vector<uint32_t> nba_queued_gen;
    uint32_t nba_gen = 1;
    void mark_nba_queued(size_t net_id);

    void step_process(size_t pid);
    void schedule_event(uint64_t wake_time, uint32_t pid);
    void queue_nba(size_t net_id, const LogicVal& val, uint32_t offset = 0, uint32_t slice_width = 0, bool is_slice = false);
    void queue_nba_mem(const std::string& scoped_mem, int64_t addr, const LogicVal& val, uint32_t offset = 0, uint32_t slice_width = 0, bool is_slice = false);
    void queue_delayed_nba(uint64_t wake_time, size_t net_id, const LogicVal& val, uint32_t offset = 0, uint32_t slice_width = 0, bool is_slice = false);
    void queue_delayed_nba_mem(uint64_t wake_time, const std::string& scoped_mem, int64_t addr, const LogicVal& val, uint32_t offset = 0, uint32_t slice_width = 0, bool is_slice = false);
    void queue_delayed_blocking(uint64_t wake_time, size_t pid, const std::string& target_name, const std::string& scope, const LogicVal& val);
    void queue_intra_event_nba(size_t trigger_net_id, EdgeType edge, size_t net_id, const LogicVal& val, uint32_t offset = 0, uint32_t slice_width = 0, bool is_slice = false);
    void queue_intra_event_blocking(size_t trigger_net_id, EdgeType edge, size_t pid, const std::string& target_name, const std::string& scope, const LogicVal& val);

    bool final_processes_executed = false;
    void execute_final_processes();

    void terminate();
    bool is_active() const { return simulation_active; }

    uint64_t get_sim_time() const { return current_sim_time; }
    void run_simulation();

    size_t get_delta_cycles() const { return delta_cycles_count; }
    size_t get_nba_commits() const { return nba_commits_count; }
    size_t get_events_dispatched() const { return time_wheel.events_dispatched(); }
};