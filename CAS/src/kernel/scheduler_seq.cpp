#include "scheduler_internal.hpp"

void StratifiedScheduler::sync_all_native_nets() {
    native_nets_u64.resize(engine.netlist.size(), 0);
    native_nets_bval.resize(engine.netlist.size(), 0);
    native_nets_next.resize(engine.netlist.size(), 0);
    native_nets_bval_next.resize(engine.netlist.size(), 0);
    native_wide_slot.assign(engine.netlist.size(), UINT32_MAX);
    num_wide_nets = 0;
    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        if (engine.netlist[i].width > 64 && engine.netlist[i].width <= 2048) {
            native_wide_slot[i] = static_cast<uint32_t>(num_wide_nets++);
        }
    }
    native_wide_aval.assign(num_wide_nets * 32, 0);
    native_wide_bval.assign(num_wide_nets * 32, 0);
    native_wide_aval_next.assign(num_wide_nets * 32, 0);
    native_wide_bval_next.assign(num_wide_nets * 32, 0);
    native_modified_mask.assign(engine.netlist.size(), 0);
    native_bval_mask.assign(engine.netlist.size(), 0);
    dirty_native_nets.clear();
    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        sync_net_to_native(i, engine.netlist[i], native_nets_u64, native_nets_bval,
                           native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
        native_nets_next[i] = engine.netlist[i].value.aval;
    }

    native_clk_net_ids.clear();
    for (auto& bp : engine.processes) {
        if ((bp.is_native_seq || bp.is_native_seq_ext) && bp.proc) {
            for (auto& sens : bp.proc->sensitivity_list) {
                if (sens.edge == EdgeType::POSEDGE) {
                    if (sens.net_id == (size_t)-1) {
                        sens.net_id = engine.get_net_id(bp.scope, sens.signal_name);
                    }
                    if (sens.net_id < engine.netlist.size()) {
                        uint32_t cid = (sens.net_id < engine.canonical_net_map.size()) ?
                                       (uint32_t)engine.canonical_net_map[sens.net_id] : (uint32_t)sens.net_id;
                        bool exists = false;
                        for (uint32_t existing : native_clk_net_ids) {
                            if (existing == cid) { exists = true; break; }
                        }
                        if (!exists) {
                            native_clk_net_ids.push_back(cid);
                        }
                        if (sens.net_id != cid) {
                            exists = false;
                            for (uint32_t existing : native_clk_net_ids) {
                                if (existing == (uint32_t)sens.net_id) { exists = true; break; }
                            }
                            if (!exists) {
                                native_clk_net_ids.push_back((uint32_t)sens.net_id);
                            }
                        }
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        const auto& nname = engine.netlist[i].name;
        if (nname == "clk_i" || nname == "clk" || nname == "clk_sys" || nname == "IO_CLK") {
            uint32_t cid = (i < engine.canonical_net_map.size()) ?
                           (uint32_t)engine.canonical_net_map[i] : (uint32_t)i;
            bool exists = false;
            for (uint32_t existing : native_clk_net_ids) {
                if (existing == cid) { exists = true; break; }
            }
            if (!exists) {
                native_clk_net_ids.push_back(cid);
            }
        }
    }

    // Populate topological RCA lookup and target records (only for RCAs actually compiled into native topo_fn)
    is_topological_rca.assign(engine.resolved_continuous_assigns.size(), 0);
    topological_target_records.clear();
    topo_src_nets.clear();
    topo_rca_list.clear();
    if (native_dispatch.is_active && native_dispatch.topological_comb_fn != nullptr) {
        const auto& topo_order = !native_dispatch.topo_rca_order.empty()
                                     ? native_dispatch.topo_rca_order
                                     : engine.get_topological_order().topological_rca_order;
        for (uint32_t rca_idx : topo_order) {
            bool is_comp = (rca_idx < native_dispatch.rca_count && native_dispatch.rca_table[rca_idx] != nullptr);
            auto it_ast = native_dispatch.topo_ast_rca_srcs.find(rca_idx);
            bool is_ast_topo = (it_ast != native_dispatch.topo_ast_rca_srcs.end() &&
                                rca_idx < native_dispatch.ast_rca_count &&
                                native_dispatch.ast_rca_table[rca_idx] != nullptr);
            if (rca_idx < engine.resolved_continuous_assigns.size() && (is_comp || is_ast_topo)) {
                const auto& rca = engine.resolved_continuous_assigns[rca_idx];
                uint32_t nid = rca.target.net_id;
                if (nid < engine.netlist.size()) {
                    uint32_t cid = (nid < engine.canonical_net_map.size()) ?
                                   (uint32_t)engine.canonical_net_map[nid] : nid;
                    bool has_mpd = false;
                    if (!engine.module_path_delays.empty()) {
                        for (const auto& mpd : engine.module_path_delays) {
                            if (mpd.dst_net_id == cid) { has_mpd = true; break; }
                        }
                    }
                    if (!has_mpd) {
                        is_topological_rca[rca_idx] = 1;
                        topo_rca_list.push_back(rca_idx);
                        if (engine.netlist[nid].width <= 64) {
                            topological_target_records.push_back({nid, cid, engine.netlist[nid].width, engine.netlist[nid].is_signed});
                        }
                        if (is_comp) {
                            for (const auto& inst : rca.compiled_expr.instructions) {
                                if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                                    topo_src_nets.push_back(inst.arg0);
                                }
                            }
                        } else {
                            if (engine.netlist[nid].width > 64) {
                                topo_src_nets.push_back(nid);
                            }
                            for (uint32_t sid : it_ast->second) {
                                topo_src_nets.push_back(sid);
                            }
                        }
                    }
                }
            }
        }
    }
    std::sort(topo_src_nets.begin(), topo_src_nets.end());
    topo_src_nets.erase(std::unique(topo_src_nets.begin(), topo_src_nets.end()), topo_src_nets.end());
    std::sort(topological_target_records.begin(), topological_target_records.end(),
        [](const TopoTargetRecord& a, const TopoTargetRecord& b) { return a.net_id < b.net_id; });
    topological_target_records.erase(
        std::unique(topological_target_records.begin(), topological_target_records.end(),
            [](const TopoTargetRecord& a, const TopoTargetRecord& b) { return a.net_id == b.net_id; }),
        topological_target_records.end());

    fixpoint_target_records.clear();
    fixpoint_check_nets.clear();
    is_fixpoint_proc.assign(engine.processes.size(), 0);
    fixpoint_proc_to_idx.assign(engine.processes.size(), UINT32_MAX);
    fixpoint_modified_flags.assign(engine.netlist.size(), 0);
    fixpoint_target_rec_idx.assign(engine.netlist.size(), UINT32_MAX);
    fixpoint_mod_list.assign(engine.netlist.size(), 0);
    fixpoint_prev_nets.assign(engine.netlist.size(), 0ULL);
    fixpoint_dirty_proc_mask.clear();
    fixpoint_deferred_proc_mask.clear();
    if (native_dispatch.is_active && native_dispatch.comb_fixpoint_fn != nullptr) {
        size_t num_fp_procs = native_dispatch.fixpoint_proc_ids.size();
        size_t num_words = (num_fp_procs + 63U) / 64U;
        if (num_words == 0) num_words = 1;
        fixpoint_dirty_proc_mask.assign(num_words, 0ULL);
        fixpoint_deferred_proc_mask.assign(num_words, 0ULL);
        for (size_t idx = 0; idx < num_fp_procs; ++idx) {
            uint32_t pid = native_dispatch.fixpoint_proc_ids[idx];
            if (pid < is_fixpoint_proc.size()) {
                is_fixpoint_proc[pid] = 1;
                fixpoint_proc_to_idx[pid] = static_cast<uint32_t>(idx);
            }
        }
        fixpoint_target_records.reserve(native_dispatch.fixpoint_targets.size());
        for (uint32_t nid : native_dispatch.fixpoint_targets) {
            if (nid < engine.netlist.size()) {
                uint32_t cid = (nid < engine.canonical_net_map.size()) ? static_cast<uint32_t>(engine.canonical_net_map[nid]) : nid;
                if (fixpoint_target_rec_idx[nid] == UINT32_MAX) {
                    fixpoint_target_rec_idx[nid] = static_cast<uint32_t>(fixpoint_target_records.size());
                    fixpoint_target_records.push_back({nid, cid, engine.netlist[nid].width, engine.netlist[nid].is_signed});
                }
            }
        }
    }
}

void StratifiedScheduler::init_scheduler() {
    sync_all_native_nets();
    if (nba_queued_gen.size() < engine.netlist.size()) {
        nba_queued_gen.assign(engine.netlist.size(), 0U);
    }
    bind_ast_runtime();
    native_seq_dst_nets.clear();
    native_seq_src_nets.clear();
    for (const auto& bp : engine.processes) {
        if (bp.is_native_seq || bp.is_native_seq_ext) {
            for (uint32_t tid : bp.comb_target_nets) {
                native_seq_dst_nets.push_back(tid);
                if (tid < engine.canonical_net_map.size()) {
                    uint32_t cid = static_cast<uint32_t>(engine.canonical_net_map[tid]);
                    if (cid != tid) native_seq_dst_nets.push_back(cid);
                }
            }
            if (bp.is_pure_fast_proc) {
                for (const auto& fa : bp.fast_assignments) {
                    native_seq_src_nets.push_back(fa.src_net_id);
                }
            }
            if (bp.is_bytecode_compiled) {
                for (const auto& inst : bp.compiled_body.instructions) {
                    if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                        native_seq_src_nets.push_back(inst.arg0);
                    }
                }
            }
        }
    }
    std::sort(native_seq_dst_nets.begin(), native_seq_dst_nets.end());
    native_seq_dst_nets.erase(std::unique(native_seq_dst_nets.begin(), native_seq_dst_nets.end()), native_seq_dst_nets.end());
    std::sort(native_seq_src_nets.begin(), native_seq_src_nets.end());
    native_seq_src_nets.erase(std::unique(native_seq_src_nets.begin(), native_seq_src_nets.end()), native_seq_src_nets.end());
    net_to_slice_bindings.assign(engine.netlist.size(), {});
    net_has_rca_driver.assign(engine.netlist.size(), 0);
    for (const auto& rca : engine.resolved_continuous_assigns) {
        if (rca.target.net_id < net_has_rca_driver.size()) {
            net_has_rca_driver[rca.target.net_id] = 1;
            size_t c = engine.get_canonical_net_id(rca.target.net_id);
            if (c < net_has_rca_driver.size()) net_has_rca_driver[c] = 1;
        }
    }
    net_slice_drive_count.assign(engine.netlist.size(), 0);
    for (const auto& b : engine.slice_bindings) {
        if (b.dst.net_id < net_slice_drive_count.size()) {
            net_slice_drive_count[b.dst.net_id]++;
            size_t c = engine.get_canonical_net_id(b.dst.net_id);
            if (c != b.dst.net_id && c < net_slice_drive_count.size()) net_slice_drive_count[c]++;
        }
    }
    for (size_t s_idx = 0; s_idx < engine.slice_bindings.size(); ++s_idx) {
        const auto& bind = engine.slice_bindings[s_idx];
        if (bind.src.net_id < engine.netlist.size()) {
            size_t canon_src = engine.get_canonical_net_id(bind.src.net_id);
            net_to_slice_bindings[canon_src].push_back((uint32_t)s_idx);
            if (bind.src.net_id != canon_src) {
                net_to_slice_bindings[bind.src.net_id].push_back((uint32_t)s_idx);
            }
        }
    }
    compute_comb_levels();
    slice_binding_enqueued.assign(engine.slice_bindings.size(), 0);
    dirty_slice_bindings.clear();
    for (uint32_t i = 0; i < engine.slice_bindings.size(); ++i) {
        enqueue_slice_binding(i);
    }
    mca_enqueued.assign(engine.memory_continuous_assigns.size(), 0);
    dirty_mcas.clear();
    for (uint32_t i = 0; i < engine.memory_continuous_assigns.size(); ++i) {
        enqueue_mca(i);
    }
    memory_fastpath.init(engine);
    has_sequential_processes = false;
    sequential_processes_info.clear();
    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        auto& bp = engine.processes[pid];
        if (bp.proc && bp.proc->type == ProcessType::SEQUENTIAL) {
            has_sequential_processes = true;
            SequentialProcessInfo spi;
            spi.pid = (uint32_t)pid;
            for (const auto& s : bp.proc->body) {
                if (dynamic_cast<DelayStatementNode*>(s.get())) {
                    spi.has_delay = true;
                    break;
                }
            }
            for (auto& sens : bp.proc->sensitivity_list) {
                if (sens.net_id == (size_t)-1) {
                    sens.net_id = engine.get_net_id(bp.scope, sens.signal_name);
                }
                size_t nid = sens.net_id;
                size_t cid = (nid != (size_t)-1) ? engine.get_canonical_net_id(nid) : (size_t)-1;
                spi.sensitivities.push_back({nid, cid, sens.edge});
            }
            sequential_processes_info.push_back(std::move(spi));
        }
    }
    seq_sens_nets.clear();
    for (const auto& spi : sequential_processes_info) {
        for (const auto& s : spi.sensitivities) {
            if (s.net_id < engine.netlist.size()) seq_sens_nets.push_back(static_cast<uint32_t>(s.net_id));
            if (s.canon_id < engine.netlist.size()) seq_sens_nets.push_back(static_cast<uint32_t>(s.canon_id));
        }
    }
    std::sort(seq_sens_nets.begin(), seq_sens_nets.end());
    seq_sens_nets.erase(std::unique(seq_sens_nets.begin(), seq_sens_nets.end()), seq_sens_nets.end());

    seq_sens_net_entries.clear();
    seq_sens_net_entries.reserve(seq_sens_nets.size());
    std::unordered_map<uint32_t, size_t> sid_to_entry;
    sid_to_entry.reserve(seq_sens_nets.size());
    for (uint32_t sid : seq_sens_nets) {
        sid_to_entry[sid] = seq_sens_net_entries.size();
        SeqSensNetEntry entry;
        entry.net_id = sid;
        seq_sens_net_entries.push_back(std::move(entry));
    }
    auto add_sens_proc = [&](size_t nid, EdgeType edge, uint32_t proc_idx) {
        if (nid >= engine.netlist.size()) return;
        auto it = sid_to_entry.find(static_cast<uint32_t>(nid));
        if (it == sid_to_entry.end()) return;
        auto& entry = seq_sens_net_entries[it->second];
        if (edge == EdgeType::POSEDGE) entry.posedge_procs.push_back(proc_idx);
        else if (edge == EdgeType::NEGEDGE) entry.negedge_procs.push_back(proc_idx);
        else if (edge == EdgeType::LEVEL) entry.level_procs.push_back(proc_idx);
    };
    for (size_t idx = 0; idx < sequential_processes_info.size(); ++idx) {
        const auto& spi = sequential_processes_info[idx];
        uint32_t pidx = static_cast<uint32_t>(idx);
        for (const auto& s : spi.sensitivities) {
            add_sens_proc(s.net_id, s.edge, pidx);
            if (s.canon_id != s.net_id) add_sens_proc(s.canon_id, s.edge, pidx);
        }
    }
    for (auto& entry : seq_sens_net_entries) {
        auto dedup = [](std::vector<uint32_t>& v) {
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end()), v.end());
        };
        dedup(entry.posedge_procs);
        dedup(entry.negedge_procs);
        dedup(entry.level_procs);
    }
    seq_proc_epoch.assign(sequential_processes_info.size(), 0);
    seq_eval_epoch = 0;

    engine.slot_modified_nets.clear();
    engine.slot_changed_nets.clear();
    for (size_t i = 0; i < engine.netlist.size(); ++i) {
        auto& n = engine.netlist[i];
        n.self_net_id = static_cast<uint32_t>(i);
        n.slot_modified_list = &engine.slot_modified_nets;
        n.slot_changed_list = &engine.slot_changed_nets;
        if (n.modified) engine.slot_modified_nets.push_back(static_cast<uint32_t>(i));
        if (n.changed_in_current_sim_time) engine.slot_changed_nets.push_back(static_cast<uint32_t>(i));
    }

    native_seq_pids.clear();
    seq_fallback_indices.clear();
    seq_fallback_indices_ready = false;
    seq_bp_ptrs.resize(engine.processes.size());
    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        seq_bp_ptrs[pid] = &engine.processes[pid];
        const auto& bp = engine.processes[pid];
        if (bp.is_native_seq || bp.is_native_seq_ext) {
            native_seq_pids.push_back(static_cast<uint32_t>(pid));
        }
    }

    // Precompute only the nets actually referenced by clocking blocks / SVA assertions
    preponed_watched_nets.clear();
    sva_needs_clock_history = false;
    if (!engine.clocking_blocks.empty() || !engine.sva_assertions.empty()) {
        std::vector<uint32_t> raw_nets;
        bool dummy_mem = false;
        std::function<bool(const ExpressionNode*)> uses_sampled = [&](const ExpressionNode* e) -> bool {
            if (!e) return false;
            if (dynamic_cast<const SysSampledFuncNode*>(e)) return true;
            if (auto u = dynamic_cast<const UnaryOpNode*>(e)) return uses_sampled(u->operand.get());
            if (auto b = dynamic_cast<const BinaryOpNode*>(e)) return uses_sampled(b->lhs.get()) || uses_sampled(b->rhs.get());
            if (auto t = dynamic_cast<const TernaryOpNode*>(e)) return uses_sampled(t->condition.get()) || uses_sampled(t->true_expr.get()) || uses_sampled(t->false_expr.get());
            if (auto c = dynamic_cast<const ConcatNode*>(e)) {
                for (const auto& el : c->elements) if (uses_sampled(el.get())) return true;
            }
            if (auto f = dynamic_cast<const FunctionCallNode*>(e)) {
                for (const auto& a : f->args) if (uses_sampled(a.get())) return true;
            }
            if (auto m = dynamic_cast<const MethodCallNode*>(e)) {
                if (uses_sampled(m->target_expr.get())) return true;
                for (const auto& a : m->args) if (uses_sampled(a.get())) return true;
            }
            if (auto sc = dynamic_cast<const SequenceConcatNode*>(e)) {
                for (const auto& el : sc->elements) if (uses_sampled(el.expr.get())) return true;
            }
            if (auto sm = dynamic_cast<const SequenceMatchItemNode*>(e)) {
                if (uses_sampled(sm->expr.get())) return true;
                for (const auto& ma : sm->match_assignments) if (uses_sampled(ma.expr.get())) return true;
            }
            return false;
        };
        for (const auto& cb : engine.clocking_blocks) {
            if (cb.clock_net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)cb.clock_net_id);
            for (const auto& kv : cb.signals) {
                if (kv.second.net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)kv.second.net_id);
            }
        }
        for (const auto& asrt : engine.sva_assertions) {
            if (asrt.clock_net_id < engine.netlist.size()) raw_nets.push_back((uint32_t)asrt.clock_net_id);
            if (asrt.disable_expr) {
                collect_read_nets(asrt.disable_expr, asrt.scope, engine, raw_nets, dummy_mem);
                if (uses_sampled(asrt.disable_expr)) sva_needs_clock_history = true;
            }
            if (asrt.antecedent) {
                collect_read_nets(asrt.antecedent, asrt.scope, engine, raw_nets, dummy_mem);
                if (uses_sampled(asrt.antecedent)) sva_needs_clock_history = true;
            }
            for (const auto& st : asrt.consequent_steps) {
                if (st.expr) {
                    collect_read_nets(st.expr, asrt.scope, engine, raw_nets, dummy_mem);
                    if (uses_sampled(st.expr)) sva_needs_clock_history = true;
                }
            }
            size_t rst_nid = engine.get_net_id(asrt.scope, "rst_ni");
            if (rst_nid == (size_t)-1) rst_nid = engine.get_net_id(asrt.scope, "rst_n");
            if (rst_nid != (size_t)-1 && rst_nid < engine.netlist.size()) raw_nets.push_back((uint32_t)rst_nid);
        }
        for (uint32_t nid : raw_nets) {
            if (nid >= engine.netlist.size()) continue;
            preponed_watched_nets.push_back(nid);
            uint32_t cid = (uint32_t)engine.get_canonical_net_id(nid);
            if (cid < engine.netlist.size()) preponed_watched_nets.push_back(cid);
            if (cid < engine.alias_members.size()) {
                for (size_t aid : engine.alias_members[cid]) {
                    if (aid < engine.netlist.size()) preponed_watched_nets.push_back((uint32_t)aid);
                }
            }
        }
        std::sort(preponed_watched_nets.begin(), preponed_watched_nets.end());
        preponed_watched_nets.erase(std::unique(preponed_watched_nets.begin(), preponed_watched_nets.end()), preponed_watched_nets.end());
        preponed_net_values.assign(engine.netlist.size(), LogicVal());
    }
}

bool StratifiedScheduler::evaluate_sequential_blocks(uint32_t triggered_net_id, EdgeType edge) {
    auto seq_fn = (current_sim_time == 0) ? nullptr
                  : ((llvm_dispatch.is_active && llvm_dispatch.seq_clock_fn != nullptr)
                     ? llvm_dispatch.seq_clock_fn
                     : (native_dispatch.is_active ? native_dispatch.seq_clock_fn : nullptr));
    auto seq_ext_fn = (current_sim_time == 0 || !native_dispatch.is_active) ? nullptr : native_dispatch.seq_ext_clock_fn;
    auto seq_safe_fn = (current_sim_time == 0 || !native_dispatch.is_active || llvm_dispatch.is_active) ? nullptr : native_dispatch.seq_safe_clock_fn;
    auto seq_ast_fn = (current_sim_time == 0 || !native_dispatch.is_active || native_dispatch.seq_ast_pids.empty()) ? nullptr : native_dispatch.seq_ast_clock_fn;
    bool seq_has_xz = false;
    if (seq_fn != nullptr && !native_seq_src_nets.empty()) {
        for (uint32_t sid : native_seq_src_nets) {
            if (sid < native_bval_mask.size() && native_bval_mask[sid]) {
                seq_fn = nullptr;
                seq_has_xz = true;
                break;
            }
        }
    }
    bool used_safe_seq = (seq_fn == nullptr && seq_has_xz && seq_safe_fn != nullptr);
    thread_local std::vector<uint8_t> seq_safe_fired;
    if (!has_sequential_processes && seq_fn == nullptr && !used_safe_seq && seq_ext_fn == nullptr && seq_ast_fn == nullptr) return false;
    bool any_triggered = false;
    if (!native_seq_fired_in_time_slot && (seq_fn != nullptr || used_safe_seq || seq_ext_fn != nullptr || seq_ast_fn != nullptr)) {
        bool clock_triggered = false;
        if (triggered_net_id != UINT32_MAX) {
            if (edge == EdgeType::POSEDGE) {
                size_t canon_trig = (triggered_net_id < engine.canonical_net_map.size()) ?
                                     engine.canonical_net_map[triggered_net_id] : triggered_net_id;
                for (uint32_t cid : native_clk_net_ids) {
                    if (cid == triggered_net_id || cid == canon_trig) {
                        clock_triggered = true;
                        break;
                    }
                }
                if (!clock_triggered && triggered_net_id < engine.netlist.size()) {
                    const auto& nname = engine.netlist[triggered_net_id].name;
                    if (nname == "clk_i" || nname == "clk" || nname == "clk_sys" || nname == "IO_CLK") {
                        clock_triggered = true;
                    }
                }
            }
        } else {
            for (uint32_t cid : native_clk_net_ids) {
                if (cid < engine.netlist.size() && engine.netlist[cid].is_posedge()) {
                    clock_triggered = true;
                    break;
                }
            }
        }

        if (clock_triggered) {
            auto& prof = CasNativeProfile::instance();
            auto t_seq_start = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            any_triggered = true;
            native_seq_fired_in_time_slot = true;
            if (native_nets_next.size() < native_nets_u64.size()) {
                native_nets_next.resize(native_nets_u64.size(), 0);
            }
            if (!native_seq_dst_nets.empty() && !memory_fastpath.bus.is_valid) {
                for (uint32_t d : native_seq_dst_nets) {
                    if (d < native_nets_u64.size()) native_nets_next[d] = native_nets_u64[d];
                }
                if (seq_ext_fn != nullptr) {
                    if (native_nets_bval_next.size() < native_nets_bval.size()) native_nets_bval_next.resize(native_nets_bval.size(), 0);
                    if (native_wide_aval_next.size() < native_wide_aval.size()) native_wide_aval_next.resize(native_wide_aval.size(), 0);
                    if (native_wide_bval_next.size() < native_wide_bval.size()) native_wide_bval_next.resize(native_wide_bval.size(), 0);
                    for (uint32_t d : native_seq_dst_nets) {
                        if (d < native_nets_bval.size()) native_nets_bval_next[d] = native_nets_bval[d];
                        uint32_t slot = (d < native_wide_slot.size()) ? native_wide_slot[d] : UINT32_MAX;
                        if (slot != UINT32_MAX) {
                            size_t base = static_cast<size_t>(slot) * 32ULL;
                            if (base + 32 <= native_wide_aval.size()) {
                                std::copy_n(native_wide_aval.data() + base, 32, native_wide_aval_next.data() + base);
                                std::copy_n(native_wide_bval.data() + base, 32, native_wide_bval_next.data() + base);
                            }
                        }
                    }
                }
            } else {
                std::copy(native_nets_u64.begin(), native_nets_u64.end(), native_nets_next.begin());
                if (seq_ext_fn != nullptr) {
                    if (native_nets_bval_next.size() < native_nets_bval.size()) native_nets_bval_next.resize(native_nets_bval.size(), 0);
                    std::copy(native_nets_bval.begin(), native_nets_bval.end(), native_nets_bval_next.begin());
                    if (native_wide_aval_next.size() < native_wide_aval.size()) native_wide_aval_next.resize(native_wide_aval.size(), 0);
                    std::copy(native_wide_aval.begin(), native_wide_aval.end(), native_wide_aval_next.begin());
                    if (native_wide_bval_next.size() < native_wide_bval.size()) native_wide_bval_next.resize(native_wide_bval.size(), 0);
                    std::copy(native_wide_bval.begin(), native_wide_bval.end(), native_wide_bval_next.begin());
                }
            }

            if (native_modified_mask.size() < native_nets_u64.size()) {
                native_modified_mask.assign(native_nets_u64.size(), 0);
            }

            NativeWholeCycleFn whole_fn = nullptr;

            if (whole_fn != nullptr && seq_ext_fn == nullptr) {
                // Fused monolithic execution: posedge flops + bulk commit + topological comb!
                whole_fn(
                    native_nets_u64.data(),
                    native_nets_next.data(),
                    native_modified_mask.data()
                );
            } else {
                auto t_sfn0 = prof.audit_hot_procs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                if (seq_fn != nullptr) {
                    seq_fn(
                        native_nets_u64.data(),
                        native_nets_next.data(),
                        native_modified_mask.data()
                    );
                } else if (used_safe_seq) {
                    seq_safe_fired.assign(engine.processes.size(), 0);
                    seq_safe_fn(
                        native_nets_u64.data(),
                        native_nets_next.data(),
                        native_modified_mask.data(),
                        native_bval_mask.data(),
                        seq_safe_fired.data()
                    );
                }
                auto t_sfn1 = prof.audit_hot_procs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                if (seq_ext_fn != nullptr) {
                    seq_ext_fn(
                        native_nets_u64.data(),
                        native_nets_bval.data(),
                        native_nets_next.data(),
                        native_nets_bval_next.data(),
                        native_wide_aval.data(),
                        native_wide_bval.data(),
                        native_wide_aval_next.data(),
                        native_wide_bval_next.data(),
                        native_modified_mask.data()
                    );
                }
                auto t_sfn2 = prof.audit_hot_procs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                if (prof.audit_hot_procs) {
                    static double s_fn_ms = 0, s_ext_ms = 0; static uint64_t s_cnt = 0;
                    s_fn_ms += std::chrono::duration<double, std::milli>(t_sfn1 - t_sfn0).count();
                    s_ext_ms += std::chrono::duration<double, std::milli>(t_sfn2 - t_sfn1).count();
                    if (++s_cnt % 490 == 0) {
                        fprintf(stderr, "[SEQ_DETAIL] calls=%llu seq_fn=%.2fms seq_ext_fn=%.2fms\n", (unsigned long long)s_cnt, s_fn_ms, s_ext_ms);
                    }
                }
            }

            dirty_native_nets.clear();
            if (!native_seq_dst_nets.empty() && !memory_fastpath.bus.is_valid) {
                for (uint32_t dst : native_seq_dst_nets) {
                    if (dst < native_modified_mask.size() && native_modified_mask[dst]) {
                        dirty_native_nets.push_back(dst);
                    } else if (dst < engine.netlist.size() && engine.netlist[dst].value.bval != 0) {
                        if (dst < native_modified_mask.size()) {
                            native_modified_mask[dst] = 1;
                            dirty_native_nets.push_back(dst);
                        }
                    }
                }
            } else {
                cas::simd::simd_extract_dirty_indices(
                    native_modified_mask.data(),
                    native_modified_mask.size(),
                    dirty_native_nets
                );
                for (uint32_t dst : native_seq_dst_nets) {
                    if (dst < engine.netlist.size() && engine.netlist[dst].value.bval != 0) {
                        if (dst < native_modified_mask.size() && !native_modified_mask[dst]) {
                            native_modified_mask[dst] = 1;
                            dirty_native_nets.push_back(dst);
                        }
                    }
                }
            }

            if (memory_fastpath.bus.is_valid) {
                memory_fastpath.service_memory_cycle(
                    engine,
                    native_nets_u64.data(),
                    native_nets_next.data(),
                    native_modified_mask.data(),
                    dirty_native_nets
                );
            }

            if (whole_fn != nullptr) {
                // Commit native clock updates to engine.netlist immediately
                commit_native_clock_updates();

                if (memory_fastpath.bus.is_valid) {
                    auto topo_fn = (llvm_dispatch.is_active && llvm_dispatch.topological_comb_fn != nullptr)
                                   ? llvm_dispatch.topological_comb_fn
                                   : (native_dispatch.is_active ? native_dispatch.topological_comb_fn : nullptr);
                    if (topo_fn != nullptr) {
                        topo_fn(native_nets_u64.data());
                    }
                }

                // Sync topological target nets to engine.netlist
                for (const auto& rec : topological_target_records) {
                    uint64_t val = native_nets_u64[rec.net_id];
                    if (val != engine.netlist[rec.net_id].value.aval || engine.netlist[rec.net_id].value.bval != 0) {
                        LogicVal lval = LogicVal::from_u64_2state(val, rec.width, rec.is_signed);
                        engine.netlist[rec.net_id].set(lval);
                        if (rec.net_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[rec.net_id]) {
                                if (other_id != rec.net_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(lval);
                                    native_nets_u64[other_id] = val;
                                }
                            }
                        }
                        notify_net_changed(rec.canon_id);
                    }
                }
                comb_dirty = false;
            } else {
                comb_dirty = true;
            }
            for (uint32_t npid : native_seq_pids) {
                auto& bp = engine.processes[npid];
                if ((seq_fn != nullptr && bp.is_native_seq) ||
                    (used_safe_seq && bp.is_native_seq && npid < seq_safe_fired.size() && seq_safe_fired[npid]) ||
                    (seq_ext_fn != nullptr && bp.is_native_seq_ext)) {
                    bp.fired_in_time_slot = true;
                }
            }
            if (seq_ast_fn != nullptr) {
                if (seq_bp_ptrs.size() != engine.processes.size()) {
                    seq_bp_ptrs.resize(engine.processes.size());
                    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
                        seq_bp_ptrs[pid] = &engine.processes[pid];
                    }
                }
                auto t_sa0 = prof.audit_hot_procs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                seq_ast_fn(&engine, seq_bp_ptrs.data());
                if (prof.audit_hot_procs) {
                    static double s_ast_ms = 0; static uint64_t sa_cnt = 0;
                    s_ast_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_sa0).count();
                    if (++sa_cnt % 490 == 0) {
                        fprintf(stderr, "[SEQ_AST_DETAIL] calls=%llu seq_ast_fn=%.2fms\n", (unsigned long long)sa_cnt, s_ast_ms);
                    }
                }
                for (uint32_t spid : native_dispatch.seq_ast_pids) {
                    engine.processes[spid].fired_in_time_slot = true;
                }
                any_triggered = true;
            }
            if (prof.enabled) {
                prof.seq_native_calls++;
                prof.seq_native_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_seq_start).count();
            }
        }
    }

    auto& prof_fb = CasNativeProfile::instance();
    if (current_sim_time > 0 && !seq_sens_net_entries.empty()) {
        seq_triggered_indices.clear();
        uint32_t epoch = ++seq_eval_epoch;
        if (epoch == 0) {
            std::fill(seq_proc_epoch.begin(), seq_proc_epoch.end(), 0);
            epoch = ++seq_eval_epoch;
        }
        auto enqueue_list = [&](const std::vector<uint32_t>& procs) {
            for (uint32_t idx : procs) {
                if (seq_proc_epoch[idx] != epoch) {
                    seq_proc_epoch[idx] = epoch;
                    seq_triggered_indices.push_back(idx);
                }
            }
        };
        for (const auto& entry : seq_sens_net_entries) {
            const auto& n = engine.netlist[entry.net_id];
            if (!(n.modified || n.changed_in_current_sim_time || n.value != n.prev_value)) continue;
            if (!entry.posedge_procs.empty() && n.is_posedge()) enqueue_list(entry.posedge_procs);
            if (!entry.negedge_procs.empty() && n.is_negedge()) enqueue_list(entry.negedge_procs);
            if (!entry.level_procs.empty()) enqueue_list(entry.level_procs);
        }
        if (seq_triggered_indices.empty()) return any_triggered;
        if (seq_triggered_indices.size() > 1) {
            std::sort(seq_triggered_indices.begin(), seq_triggered_indices.end());
        }
    } else if (current_sim_time > 0 && !seq_sens_nets.empty()) {
        return any_triggered;
    }

    if (current_sim_time > 0 && native_dispatch.is_active && !native_dispatch.seq_ast_groups.empty() &&
        (triggered_net_id == UINT32_MAX || edge == EdgeType::POSEDGE)) {
        auto t_sag = prof_fb.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        size_t canon_trig = (triggered_net_id != UINT32_MAX && triggered_net_id < engine.canonical_net_map.size())
                            ? engine.canonical_net_map[triggered_net_id] : triggered_net_id;
        for (const auto& grp : native_dispatch.seq_ast_groups) {
            if (!grp.fn || grp.pids.empty()) continue;
            if (engine.processes[grp.pids[0]].fired_in_time_slot) continue;
            bool match = false;
            if (triggered_net_id != UINT32_MAX) {
                match = (grp.clk_canon == triggered_net_id || grp.clk_canon == canon_trig);
            } else {
                match = (grp.clk_canon < engine.netlist.size() && engine.netlist[grp.clk_canon].is_posedge());
            }
            if (!match || !grp.fn) continue;
            if (native_dispatch.bp_ptrs.size() != engine.processes.size()) {
                native_dispatch.bp_ptrs.resize(engine.processes.size());
                for (size_t pi = 0; pi < engine.processes.size(); ++pi) {
                    native_dispatch.bp_ptrs[pi] = const_cast<BoundProcess*>(&engine.processes[pi]);
                }
            }
            if (prof_fb.audit_hot_procs && native_dispatch.ast_proc_table != nullptr) {
                for (uint32_t spid : grp.pids) {
                    if (spid < native_dispatch.ast_proc_count && native_dispatch.ast_proc_table[spid] != nullptr) {
                        auto t_one = std::chrono::steady_clock::now();
                        ProcessContextGuard ctx_guard(engine, spid);
                        native_dispatch.ast_proc_table[spid](&engine, native_dispatch.bp_ptrs[spid]);
                        double d_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_one).count();
                        auto& e = prof_fb.hot_seq_fb[spid];
                        e.first++;
                        e.second += d_ms;
                    }
                }
            } else {
                grp.fn(&engine, native_dispatch.bp_ptrs.data());
            }
            for (uint32_t spid : grp.pids) {
                if (spid < engine.processes.size()) {
                    engine.processes[spid].fired_in_time_slot = true;
                }
            }
            any_triggered = true;
        }
        if (prof_fb.enabled) {
            double dt_sag = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_sag).count();
            prof_fb.seq_native_ms += dt_sag;
            if (prof_fb.audit_hot_procs) {
                static double s_sag_ms = 0; static uint64_t sag_cnt = 0;
                s_sag_ms += dt_sag;
                if (++sag_cnt % 490 == 0) {
                    fprintf(stderr, "[SEQ_GRP_DETAIL] calls=%llu seq_ast_groups=%.2fms\n", (unsigned long long)sag_cnt, s_sag_ms);
                }
            }
        }
    }

    auto t_fb_start = prof_fb.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    uint64_t fb_calls = 0;
    auto dispatch_seq_proc = [&](const SequentialProcessInfo& spi, BoundProcess& bp) {
        fb_calls++;
        any_triggered = true;
        comb_dirty = true;
        bp.fired_in_time_slot = true;
        auto t_one = prof_fb.audit_hot_procs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        bool used_ast_proc = false;
        bool used_interp = false;
        if (spi.has_delay) {
            bp.completed = false;
            bp.pc = 0;
            step_process(bp.pid);
        } else if (current_sim_time > 0 && bp.pid < native_dispatch.ast_proc_count && native_dispatch.ast_proc_table[bp.pid] != nullptr) {
            used_ast_proc = true;
            ProcessContextGuard ctx_guard(engine, bp.pid);
            native_dispatch.ast_proc_table[bp.pid](&engine, const_cast<BoundProcess*>(&bp));
        } else if (bp.is_pure_fast_proc) {
            engine.evaluator.execute_fast_assignments(bp);
        } else if (bp.is_bytecode_compiled) {
            execute_comb_proc_bytecode(bp);
        } else {
            used_interp = true;
            ProcessContextGuard ctx_guard(engine, bp.pid);
            for (auto& stmt : bp.proc->body) {
                engine.evaluator.execute_statement(stmt.get(), bp);
            }
        }
        if (prof_fb.audit_hot_procs) {
            double d_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_one).count();
            auto& e = prof_fb.hot_seq_fb[static_cast<uint32_t>(bp.pid)];
            e.first++;
            e.second += d_ms;
            if (used_ast_proc) { prof_fb.seq_fb_ast_proc_calls++; prof_fb.seq_fb_ast_proc_ms += d_ms; }
            else if (used_interp) { prof_fb.seq_fb_interp_calls++; prof_fb.seq_fb_interp_ms += d_ms; }
        }
    };

    if (current_sim_time > 0) {
        for (uint32_t idx : seq_triggered_indices) {
            const auto& spi = sequential_processes_info[idx];
            auto& bp = engine.processes[spi.pid];
            if (bp.fired_in_time_slot) continue;
            if (native_seq_fired_in_time_slot &&
                (((seq_fn != nullptr || (used_safe_seq && bp.pid < seq_safe_fired.size() && seq_safe_fired[bp.pid])) && bp.is_native_seq) ||
                 (seq_ext_fn != nullptr && bp.is_native_seq_ext))) continue;
            dispatch_seq_proc(spi, bp);
        }
    } else {
        for (size_t fi = 0; fi < sequential_processes_info.size(); ++fi) {
            const auto& spi = sequential_processes_info[fi];
            auto& bp = engine.processes[spi.pid];
            if (bp.fired_in_time_slot) continue;
            if (native_seq_fired_in_time_slot &&
                (((seq_fn != nullptr || (used_safe_seq && bp.pid < seq_safe_fired.size() && seq_safe_fired[bp.pid])) && bp.is_native_seq) ||
                 (seq_ext_fn != nullptr && bp.is_native_seq_ext))) continue;

            bool triggered = false;
            for (const auto& sens : spi.sensitivities) {
                size_t net_id = sens.net_id;
                if (net_id == (size_t)-1) continue;
                const auto& net = engine.netlist[net_id];
                size_t canon_id = sens.canon_id;
                const bool has_distinct_canon = (canon_id != net_id && canon_id < engine.netlist.size());

                if (sens.edge == EdgeType::POSEDGE) {
                    if (net.is_posedge() || (has_distinct_canon && engine.netlist[canon_id].is_posedge())) { triggered = true; break; }
                } else if (sens.edge == EdgeType::NEGEDGE) {
                    if (net.is_negedge() || (has_distinct_canon && engine.netlist[canon_id].is_negedge())) { triggered = true; break; }
                    if (spi.sensitivities.size() > 1 &&
                        ((net.value.bval == 0 && (net.value.aval & 1) == 0) ||
                         (has_distinct_canon && engine.netlist[canon_id].value.bval == 0 && (engine.netlist[canon_id].value.aval & 1) == 0))) {
                        triggered = true; break;
                    }
                } else if (sens.edge == EdgeType::LEVEL) {
                    if (net.modified || net.changed_in_current_sim_time || net.value != net.prev_value ||
                        (has_distinct_canon && (engine.netlist[canon_id].modified || engine.netlist[canon_id].changed_in_current_sim_time || engine.netlist[canon_id].value != engine.netlist[canon_id].prev_value))) {
                        triggered = true; break;
                    }
                }
            }

            if (triggered) {
                dispatch_seq_proc(spi, bp);
            }
        }
    }
    if (prof_fb.enabled && fb_calls > 0) {
        prof_fb.seq_fallback_calls += fb_calls;
        prof_fb.seq_fallback_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_fb_start).count();
    }
    return any_triggered;
}

bool StratifiedScheduler::commit_native_clock_updates() {
    if (dirty_native_nets.empty()) return false;

    comb_dirty = true;
    nba_commits_count++;

    for (uint32_t dst : dirty_native_nets) {
        if (dst >= engine.netlist.size()) continue;
        uint8_t mask_bits = native_modified_mask[dst];
        native_modified_mask[dst] = 0;

        size_t target_id = (dst < engine.canonical_net_map.size()) ? engine.canonical_net_map[dst] : dst;
        if (engine.netlist[target_id].has_procedural_assign) continue;

        const auto& tnet = engine.netlist[target_id];
        LogicVal lval;
        uint64_t new_aval = 0, new_bval = 0;
        if ((mask_bits & 4U) && tnet.width > 64) {
            lval = LogicVal(tnet.width, 0ULL, 0ULL, tnet.is_signed);
            size_t nw = (tnet.width + 63) / 64;
            uint32_t dslot = (dst < native_wide_slot.size()) ? native_wide_slot[dst] : UINT32_MAX;
            uint32_t tslot = (target_id < native_wide_slot.size()) ? native_wide_slot[target_id] : UINT32_MAX;
            if (dslot != UINT32_MAX) {
                for (size_t w = 0; w < nw && w < 32; ++w) {
                    uint64_t wa = native_wide_aval_next[static_cast<size_t>(dslot) * 32 + w];
                    uint64_t wb = tnet.is_2state ? 0ULL : native_wide_bval_next[static_cast<size_t>(dslot) * 32 + w];
                    lval.wide_aval[w] = wa;
                    lval.wide_bval[w] = wb;
                    native_wide_aval[static_cast<size_t>(dslot) * 32 + w] = wa;
                    native_wide_bval[static_cast<size_t>(dslot) * 32 + w] = wb;
                    if (target_id != dst && tslot != UINT32_MAX) {
                        native_wide_aval[static_cast<size_t>(tslot) * 32 + w] = wa;
                        native_wide_bval[static_cast<size_t>(tslot) * 32 + w] = wb;
                    }
                }
            }
            lval.mask();
            new_aval = lval.wide_aval[0];
            new_bval = lval.wide_bval[0];
        } else if (mask_bits & 2U) {
            new_aval = native_nets_next[dst];
            new_bval = tnet.is_2state ? 0ULL : native_nets_bval_next[dst];
            lval = LogicVal(tnet.width, new_aval, new_bval, tnet.is_signed);
            new_aval = lval.aval;
            new_bval = lval.bval;
        } else {
            new_aval = native_nets_next[dst];
            new_bval = 0ULL;
            lval = LogicVal::from_u64_2state(new_aval, tnet.width, tnet.is_signed);
        }

        if (tnet.width <= 64 && tnet.value.width == tnet.width &&
            tnet.value.wide_aval.empty() && tnet.value.wide_bval.empty() &&
            tnet.value.aval == lval.aval && tnet.value.bval == lval.bval) {
            continue;
        }
        if (tnet.width > 64 && tnet.value == lval) {
            continue;
        }

        native_nets_u64[dst] = new_aval;
        if (dst < native_nets_bval.size()) native_nets_bval[dst] = new_bval;
        if (dst < native_bval_mask.size()) native_bval_mask[dst] = (new_bval != 0) ? 1 : 0;

        engine.netlist[target_id].set(lval);
        if (target_id < native_nets_u64.size()) native_nets_u64[target_id] = new_aval;
        if (target_id < native_nets_bval.size()) native_nets_bval[target_id] = new_bval;
        if (target_id < native_bval_mask.size()) native_bval_mask[target_id] = (new_bval != 0) ? 1 : 0;

        if (dst != target_id) {
            engine.netlist[dst].set(lval);
        }

        if (target_id < engine.alias_members.size()) {
            for (size_t other_id : engine.alias_members[target_id]) {
                if (other_id != target_id && other_id < engine.netlist.size()) {
                    engine.netlist[other_id].set(lval);
                    if (other_id < native_nets_u64.size()) native_nets_u64[other_id] = new_aval;
                    if (other_id < native_nets_bval.size()) native_nets_bval[other_id] = new_bval;
                    if (other_id < native_bval_mask.size()) native_bval_mask[other_id] = (new_bval != 0) ? 1 : 0;
                    if ((mask_bits & 4U) && tnet.width > 64) {
                        uint32_t oslot = (other_id < native_wide_slot.size()) ? native_wide_slot[other_id] : UINT32_MAX;
                        if (oslot != UINT32_MAX) {
                            size_t nw = (tnet.width + 63) / 64;
                            for (size_t w = 0; w < nw && w < 32; ++w) {
                                native_wide_aval[static_cast<size_t>(oslot) * 32 + w] = lval.wide_aval[w];
                                native_wide_bval[static_cast<size_t>(oslot) * 32 + w] = lval.wide_bval[w];
                            }
                        }
                    }
                }
            }
        }
        notify_net_changed(target_id);
    }
    dirty_native_nets.clear();
    return true;
}

bool StratifiedScheduler::commit_nba_updates() {
    auto& prof = CasNativeProfile::instance();
    auto t_nba_start = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    bool native_committed = commit_native_clock_updates();

    if (!native_committed && nba_queue.empty() && nba_mem_queue.empty() && nba_event_queue.empty()) return false;
    comb_dirty = true;

    if (!nba_queue.empty()) {
        nba_commits_count++;
        for (const auto& update : nba_queue) {
            size_t target_id = (update.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[update.net_id] : update.net_id;
            if (!engine.netlist[target_id].has_procedural_assign) {
                auto& target_net = engine.netlist[target_id];
                const bool fast_u64 = (target_net.width <= 64 && !target_net.value.is_real &&
                                       !target_net.value.is_string && !target_net.value.is_unpacked &&
                                       target_net.value.wide_aval.empty() && target_net.value.wide_bval.empty());
                if (fast_u64 && !update.is_slice) {
                    if (target_net.value.aval == update.val.aval && target_net.value.bval == update.val.bval &&
                        !update.val.is_real && !update.val.is_string && !update.val.is_unpacked &&
                        update.val.wide_aval.empty()) {
                        continue;
                    }
                    uint64_t old_a = target_net.value.aval;
                    uint64_t old_b = target_net.value.bval;
                    target_net.set(update.val);
                    if (target_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[target_id]) {
                            if (other_id != target_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(update.val);
                            }
                        }
                    }
                    if (target_net.value.aval != old_a || target_net.value.bval != old_b) {
                        notify_net_changed(target_id);
                    }
                } else {
                    if (!update.is_slice && target_net.value == update.val) continue;
                    LogicVal old_val = target_net.value;
                    if (update.is_slice) {
                        LogicVal new_val = target_net.value;
                        new_val.deposit_slice(update.offset, update.slice_width, update.val);
                        target_net.set(new_val);
                        if (target_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[target_id]) {
                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(new_val);
                                }
                            }
                        }
                    } else {
                        target_net.set(update.val);
                        if (target_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[target_id]) {
                                if (other_id != target_id && other_id < engine.netlist.size()) {
                                    engine.netlist[other_id].set(update.val);
                                }
                            }
                        }
                    }
                    if (target_net.value != old_val) {
                        notify_net_changed(target_id);
                    }
                }
            }
        }
        nba_queue.clear();
        ++nba_gen;
        if (nba_gen == 0) {
            std::fill(nba_queued_gen.begin(), nba_queued_gen.end(), 0U);
            nba_gen = 1;
        }
    }

    for (const auto& mem_up : nba_mem_queue) {
        MemoryArray* mem_ptr = mem_up.mem_ptr;
        if (!mem_ptr) {
            auto it = engine.memory_map.find(mem_up.mem_scoped_name);
            if (it != engine.memory_map.end()) mem_ptr = &it->second;
        }
        if (mem_ptr) {
            auto& mem = *mem_ptr;
            LogicVal old_v = mem.get_raw_word(mem_up.addr);
            if (mem_up.is_slice) {
                LogicVal cur = old_v;
                cur.deposit_slice(mem_up.offset, mem_up.slice_width, mem_up.val);
                mem.set_raw_word(mem_up.addr, cur);
            } else {
                mem.set_raw_word(mem_up.addr, mem_up.val);
            }
            if (mem.get_raw_word(mem_up.addr) != old_v) {
                notify_mem_changed(mem_up.mem_scoped_name);
            }
        }
    }
    nba_mem_queue.clear();

    if (!nba_event_queue.empty()) {
        std::vector<NBAEventItem> current_events = std::move(nba_event_queue);
        nba_event_queue.clear();
        for (const auto& ev_item : current_events) {
            trigger_named_event_id(ev_item.event_id);
        }
    }

    if (prof.enabled) {
        prof.commit_nba_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_nba_start).count();
    }
    return true;
}

bool StratifiedScheduler::resume_waiting_processes(bool for_reactive) {
    bool resumed_any = false;

    for (size_t pid = 0; pid < engine.processes.size(); ++pid) {
        auto& bp = engine.processes[pid];
        if (!bp.wait_target.active) continue;
        if (bp.is_reactive != for_reactive) continue;

        if (bp.wait_target.target_local) {
            if (bp.wait_target.target_local->change_counter > bp.wait_target.initial_local_cc) {
                bp.wait_target.active = false;
                bp.wait_target.target_local = nullptr;
                step_process(pid);
                resumed_any = true;
            }
            continue;
        }

        const auto& net = engine.netlist[bp.wait_target.net_id];
        size_t canon_id = engine.get_canonical_net_id(bp.wait_target.net_id);
        const auto& canon_net = engine.netlist[canon_id];
        uint64_t current_cc = std::max(net.change_counter, canon_net.change_counter);
        if (current_cc <= bp.wait_target.initial_change_counter) continue;

        bool event_matched = false;

        if (bp.wait_target.edge == EdgeType::POSEDGE && (net.is_posedge() || canon_net.is_posedge())) {
            event_matched = true;
        } else if (bp.wait_target.edge == EdgeType::NEGEDGE && (net.is_negedge() || canon_net.is_negedge())) {
            event_matched = true;
        } else if (bp.wait_target.edge == EdgeType::LEVEL) {
            event_matched = true;
        }

        if (event_matched) {
            bp.wait_target.active = false;
            step_process(pid);
            resumed_any = true;
        }
    }

    return resumed_any;
}

void StratifiedScheduler::check_program_completion() {
    bool has_program = false;
    bool all_completed = true;

    for (const auto& bp : engine.processes) {
        if (bp.is_program_process) {
            has_program = true;
            if (!bp.completed) {
                all_completed = false;
                break;
            }
        }
    }

    if (has_program && all_completed) {
        terminate();
    }
}

