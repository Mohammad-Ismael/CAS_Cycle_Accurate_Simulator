#include "scheduler_internal.hpp"
#include "kernel/ast_codegen.hpp"
#include <cxxabi.h>
#include <typeinfo>

namespace {
struct RtAuditEntry {
    uint64_t count = 0;
    std::string kind;
    uint32_t pid = UINT32_MAX;
    std::string scope;
    std::string node_type;
};
struct RtAuditState {
    bool enabled = false;
    bool registered = false;
    uint64_t total_leaf_u64 = 0;
    uint64_t total_exec_stmt = 0;
    std::unordered_map<const void*, RtAuditEntry> entries;
};
RtAuditState& get_rt_audit() {
    static RtAuditState st = []() {
        RtAuditState s;
        const char* env = std::getenv("CAS_AUDIT_RT_CALLS");
        s.enabled = (env && env[0] == '1');
        return s;
    }();
    return st;
}
std::string demangle_node_name(const char* raw) {
    int status = 0;
    char* dem = abi::__cxa_demangle(raw, nullptr, nullptr, &status);
    std::string out = (status == 0 && dem) ? std::string(dem) : std::string(raw ? raw : "unknown");
    if (dem) std::free(dem);
    return out;
}
void record_rt_audit(const void* ptr, const char* kind, uint32_t pid, const std::string& scope, const char* raw_type) {
    auto& st = get_rt_audit();
    if (kind[0] == 'L') st.total_leaf_u64++;
    else st.total_exec_stmt++;
    auto& e = st.entries[ptr];
    if (e.count == 0) {
        e.kind = kind;
        e.pid = pid;
        e.scope = scope;
        e.node_type = demangle_node_name(raw_type);
    }
    e.count++;
}
} // namespace

void cas_print_rt_audit_report() {
    auto& st = get_rt_audit();
    if (!st.enabled) return;
    std::vector<std::pair<uint64_t, const RtAuditEntry*>> leaf_sorted, stmt_sorted;
    std::unordered_map<std::string, uint64_t> by_type;
    for (const auto& kv : st.entries) {
        by_type[kv.second.kind + ":" + kv.second.node_type] += kv.second.count;
        if (kv.second.kind == "LEAF_U64") leaf_sorted.emplace_back(kv.second.count, &kv.second);
        else stmt_sorted.emplace_back(kv.second.count, &kv.second);
    }
    std::sort(leaf_sorted.begin(), leaf_sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::sort(stmt_sorted.begin(), stmt_sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::pair<uint64_t, std::string>> type_sorted;
    for (const auto& kv : by_type) type_sorted.emplace_back(kv.second, kv.first);
    std::sort(type_sorted.begin(), type_sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::cout << "[CAS_AUDIT_RT_CALLS] total_leaf_u64=" << st.total_leaf_u64
              << " total_exec_stmt=" << st.total_exec_stmt
              << " unique_sites=" << st.entries.size() << "\n";
    std::cout << "  --- By (Kind:NodeType) ---\n";
    for (size_t i = 0; i < type_sorted.size() && i < 15; ++i) {
        std::cout << "    #" << (i + 1) << " calls=" << type_sorted[i].first << " " << type_sorted[i].second << "\n";
    }
    std::cout << "  --- Top 10 LEAF_U64 ---\n";
    for (size_t i = 0; i < leaf_sorted.size() && i < 10; ++i) {
        const auto* e = leaf_sorted[i].second;
        std::cout << "    #" << (i + 1) << " calls=" << e->count
                  << " pid=" << (e->pid == UINT32_MAX ? std::string("RCA") : std::to_string(e->pid))
                  << " node=" << e->node_type << " scope=" << e->scope << "\n";
    }
    std::cout << "  --- Top 10 EXEC_STMT ---\n";
    for (size_t i = 0; i < stmt_sorted.size() && i < 10; ++i) {
        const auto* e = stmt_sorted[i].second;
        std::cout << "    #" << (i + 1) << " calls=" << e->count
                  << " pid=" << (e->pid == UINT32_MAX ? std::string("RCA") : std::to_string(e->pid))
                  << " node=" << e->node_type << " scope=" << e->scope << "\n";
    }
}

uint64_t StratifiedScheduler::cas_ast_eval_expr_u64(void* eng, void* expr_ptr, const char* scope_cstr, uint64_t* out_bval, uint32_t* out_w) {
    Engine* engine = static_cast<Engine*>(eng);
    std::string sc = scope_cstr ? std::string(scope_cstr) : std::string();
    auto* expr = static_cast<ExpressionNode*>(expr_ptr);
    if (get_rt_audit().enabled && expr) {
        record_rt_audit(expr_ptr, "LEAF_U64", engine->scheduler.current_running_comb_proc, sc, typeid(*expr).name());
    }
    LogicVal v = engine->evaluator.eval_expr(expr, sc);
    if (v.is_unpacked || v.is_real || v.is_string) {
        if (out_w) *out_w = 0;
        if (out_bval) *out_bval = ~0ULL;
        return 0ULL;
    }
    if (out_w) *out_w = v.width;
    if (out_bval) {
        if (!v.wide_bval.empty()) {
            uint64_t b = 0;
            for (uint64_t w : v.wide_bval) b |= w;
            *out_bval = b;
        } else {
            *out_bval = v.bval;
        }
    }
    return v.aval;
}

void StratifiedScheduler::cas_ast_write_net_u64(void* eng, uint32_t net_id, uint64_t val) {
    static_cast<Engine*>(eng)->scheduler.ast_write_net_u64(net_id, val);
}

void StratifiedScheduler::sync_wide_words_inplace(
    Engine* engine,
    StratifiedScheduler& sched,
    size_t canon_id,
    size_t net_id,
    size_t w0,
    size_t nw_changed,
    const LogicVal& cv
) {
    size_t tot_nw = cv.wide_aval.size();
    bool wrote_nonzero_b = false;
    for (size_t k = 0; k < nw_changed && w0 + k < cv.wide_bval.size(); ++k) {
        if (cv.wide_bval[w0 + k] != 0ULL) { wrote_nonzero_b = true; break; }
    }
    auto sync_one = [&](size_t id, bool copy_net_words) {
        if (id >= engine->netlist.size()) return;
        Net& n = engine->netlist[id];
        bool can_fast = (!copy_net_words) ||
                        (n.width == cv.width && n.value.width == cv.width &&
                         n.value.wide_aval.size() >= tot_nw && n.value.wide_bval.size() >= tot_nw);
        if (!can_fast) {
            n.set(cv);
            sync_net_to_native(id, n, sched.native_nets_u64, sched.native_nets_bval,
                               sched.native_wide_aval, sched.native_wide_bval,
                               sched.native_bval_mask, sched.native_wide_slot);
            return;
        }
        if (copy_net_words) {
            uint64_t old_a = n.value.aval, old_b = n.value.bval;
            for (size_t k = 0; k < nw_changed && w0 + k < tot_nw; ++k) {
                n.value.wide_aval[w0 + k] = cv.wide_aval[w0 + k];
                n.value.wide_bval[w0 + k] = cv.wide_bval[w0 + k];
            }
            if (w0 == 0) {
                n.value.aval = cv.aval;
                n.value.bval = cv.bval;
            }
            n.prev_value.aval = old_a;
            n.prev_value.bval = old_b;
            n.modified = true;
            n.change_counter++;
            Net::global_net_change_count++;
            n.changed_in_current_sim_time = true;
        } else {
            n.modified = true;
            n.change_counter++;
            Net::global_net_change_count++;
            n.changed_in_current_sim_time = true;
        }
        if (id < sched.native_nets_u64.size() && w0 == 0) {
            sched.native_nets_u64[id] = n.value.aval;
            sched.native_nets_bval[id] = n.value.bval;
        }
        if (n.width <= 2048 && id < sched.native_wide_slot.size()) {
            uint32_t slot = sched.native_wide_slot[id];
            if (slot != UINT32_MAX && static_cast<size_t>(slot) * 32ULL + 31ULL < sched.native_wide_aval.size()) {
                size_t base = static_cast<size_t>(slot) * 32ULL;
                for (size_t k = 0; k < nw_changed && w0 + k < 32ULL && w0 + k < tot_nw; ++k) {
                    sched.native_wide_aval[base + w0 + k] = n.value.wide_aval[w0 + k];
                    sched.native_wide_bval[base + w0 + k] = n.value.wide_bval[w0 + k];
                }
            }
        }
        if (id < sched.native_bval_mask.size()) {
            if (wrote_nonzero_b) {
                sched.native_bval_mask[id] = 1;
            } else if (sched.native_bval_mask[id] != 0) {
                bool has_b = (n.value.bval != 0);
                if (!has_b && n.width <= 2048) {
                    size_t nw_full = (n.width + 63U) / 64U;
                    for (size_t w = 0; w < nw_full && w < 32 && w < n.value.wide_bval.size(); ++w) {
                        if (n.value.wide_bval[w] != 0) { has_b = true; break; }
                    }
                }
                sched.native_bval_mask[id] = has_b ? 1 : 0;
            }
        }
    };
    sync_one(canon_id, false);
    if (net_id != canon_id) sync_one(net_id, true);
    if (canon_id < engine->alias_members.size()) {
        for (size_t oid : engine->alias_members[canon_id]) {
            if (oid != net_id && oid != canon_id) sync_one(oid, true);
        }
    }
}

void StratifiedScheduler::cas_ast_write_net_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || width > 64) return;
    size_t canon_id = engine->get_canonical_net_id(net_id);
    uint32_t net_w = engine->netlist[canon_id].width;
    if (lsb >= net_w) return;
    if (lsb + width > net_w) width = net_w - lsb;
    uint64_t fmask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL);
    uint64_t masked = val & fmask;
    if (net_w <= 64 && engine->netlist[canon_id].value.bval == 0 && engine->netlist[canon_id].value.wide_bval.empty()) {
        uint64_t cur = engine->netlist[canon_id].value.aval;
        uint64_t next = (cur & ~(fmask << lsb)) | (masked << lsb);
        engine->scheduler.ast_write_net_u64(net_id, next);
        return;
    }
    if (net_w > 64) {
        LogicVal& cv = engine->netlist[canon_id].value;
        size_t tot_nw = (net_w + 63U) >> 6U;
        uint32_t wi = lsb >> 6U;
        uint32_t bo = lsb & 63U;
        uint64_t cur_a = (wi < cv.wide_aval.size()) ? (cv.wide_aval[wi] >> bo) : 0ULL;
        uint64_t cur_b = (wi < cv.wide_bval.size()) ? (cv.wide_bval[wi] >> bo) : 0ULL;
        if (bo + width > 64U) {
            uint32_t sh = 64U - bo;
            if (wi + 1U < cv.wide_aval.size()) cur_a |= (cv.wide_aval[wi + 1U] << sh);
            if (wi + 1U < cv.wide_bval.size()) cur_b |= (cv.wide_bval[wi + 1U] << sh);
        }
        if ((cur_b & fmask) == 0ULL && (cur_a & fmask) == masked) {
            return;
        }
        if (cv.wide_aval.size() < tot_nw) { cv.wide_aval.resize(tot_nw, 0ULL); cv.wide_aval[0] = cv.aval; }
        if (cv.wide_bval.size() < tot_nw) { cv.wide_bval.resize(tot_nw, 0ULL); cv.wide_bval[0] = cv.bval; }
        uint64_t lo_m = fmask << bo;
        cv.wide_aval[wi] = (cv.wide_aval[wi] & ~lo_m) | (masked << bo);
        cv.wide_bval[wi] &= ~lo_m;
        if (bo + width > 64U && wi + 1U < tot_nw) {
            uint32_t hi_w = (bo + width) - 64U;
            uint64_t hi_m = (hi_w >= 64U) ? ~0ULL : ((1ULL << hi_w) - 1ULL);
            uint32_t sh = 64U - bo;
            cv.wide_aval[wi + 1U] = (cv.wide_aval[wi + 1U] & ~hi_m) | ((masked >> sh) & hi_m);
            cv.wide_bval[wi + 1U] &= ~hi_m;
        }
        cv.aval = cv.wide_aval[0];
        cv.bval = cv.wide_bval[0];
        auto& sched = engine->scheduler;
        size_t nw_changed = (bo + width > 64U && wi + 1U < tot_nw) ? 2U : 1U;
        sync_wide_words_inplace(engine, sched, canon_id, net_id, wi, nw_changed, cv);
        sched.notify_net_changed(canon_id);
        return;
    }
    NetSliceRef ref{net_id, lsb, width};
    LogicVal slice_val(width, masked, 0ULL, false);
    LogicVal cur = engine->evaluator.read_slice(ref);
    if (cur != slice_val) {
        engine->evaluator.write_slice(ref, slice_val);
        auto& sched = engine->scheduler;
        sync_net_to_native(net_id, engine->netlist[net_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        if (canon_id != net_id && canon_id < engine->netlist.size()) {
            sync_net_to_native(canon_id, engine->netlist[canon_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        }
        if (canon_id < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[canon_id]) {
                if (oid != net_id && oid < engine->netlist.size()) {
                    sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
            }
        }
        sched.notify_net_changed(canon_id);
    }
}

void StratifiedScheduler::cas_ast_write_net_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || width > 64) return;
    size_t canon_id = engine->get_canonical_net_id(net_id);
    auto& n = engine->netlist[canon_id];
    uint32_t net_w = n.width;
    if (lsb >= net_w) return;
    if (lsb + width > net_w) width = net_w - lsb;
    if (net_w <= 64) {
        uint64_t fmask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL);
        uint64_t nmask = (net_w >= 64) ? ~0ULL : ((1ULL << net_w) - 1ULL);
        uint64_t na = ((n.value.aval & ~(fmask << lsb)) | ((aval & fmask) << lsb)) & nmask;
        uint64_t nb = ((n.value.bval & ~(fmask << lsb)) | ((bval & fmask) << lsb)) & nmask;
        if (n.type_name == "bit" || n.type_name == "int" || n.type_name == "byte" || n.type_name == "shortint" || n.type_name == "longint") {
            na &= ~nb; nb = 0ULL;
        }
        if (na == n.value.aval && nb == n.value.bval) return;
        LogicVal lv(net_w, na, nb, n.is_signed);
        n.set(lv);
        sync_net_to_native(canon_id, n, engine->scheduler.native_nets_u64, engine->scheduler.native_nets_bval,
                           engine->scheduler.native_wide_aval, engine->scheduler.native_wide_bval,
                           engine->scheduler.native_bval_mask, engine->scheduler.native_wide_slot);
        if (canon_id < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[canon_id]) {
                if (oid != canon_id && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(lv);
                    sync_net_to_native(oid, engine->netlist[oid], engine->scheduler.native_nets_u64, engine->scheduler.native_nets_bval,
                                       engine->scheduler.native_wide_aval, engine->scheduler.native_wide_bval,
                                       engine->scheduler.native_bval_mask, engine->scheduler.native_wide_slot);
                }
            }
        }
        engine->scheduler.notify_net_changed(canon_id);
        return;
    }
    cas_ast_write_huge_slice_4s(eng, net_id, lsb, width, &aval, &bval);
}

void StratifiedScheduler::cas_ast_exec_stmt(void* eng, void* stmt_ptr, void* bp_ptr) {
    Engine* engine = static_cast<Engine*>(eng);
    auto* stmt = static_cast<StatementNode*>(stmt_ptr);
    auto* bp = static_cast<BoundProcess*>(bp_ptr);
    if (get_rt_audit().enabled && stmt) {
        record_rt_audit(stmt_ptr, "EXEC_STMT", engine->scheduler.current_running_comb_proc, bp ? bp->scope : std::string(), typeid(*stmt).name());
    }
    auto& sched = engine->scheduler;
    const bool track_dirty = (sched.native_dispatch.is_active && sched.current_running_comb_proc != UINT32_MAX);
    const bool prev_in_exec = sched.in_cas_ast_exec_stmt;
    if (track_dirty && !prev_in_exec) {
        sched.cas_exec_dirty_nets.clear();
        ++sched.cas_exec_gen;
        if (sched.cas_exec_gen == 0) {
            std::fill(sched.cas_exec_dirty_gen.begin(), sched.cas_exec_dirty_gen.end(), 0);
            sched.cas_exec_gen = 1;
        }
        sched.in_cas_ast_exec_stmt = true;
    }
    engine->evaluator.execute_statement(stmt, *bp);
    if (track_dirty && !prev_in_exec) {
        sched.in_cas_ast_exec_stmt = false;
        for (size_t nid : sched.cas_exec_dirty_nets) {
            if (nid < engine->netlist.size()) {
                sync_net_to_native(nid, engine->netlist[nid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                size_t cid = engine->get_canonical_net_id(nid);
                if (cid != nid && cid < engine->netlist.size()) {
                    sync_net_to_native(cid, engine->netlist[cid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
                if (cid < engine->alias_members.size()) {
                    for (size_t oid : engine->alias_members[cid]) {
                        if (oid != nid && oid < engine->netlist.size()) {
                            sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                        }
                    }
                }
            }
        }
        sched.cas_exec_dirty_nets.clear();
    }
}

void StratifiedScheduler::cas_ast_eval_rca(void* eng, void* rca_ptr) {
    Engine* engine = static_cast<Engine*>(eng);
    auto* rca = static_cast<ResolvedContinuousAssign*>(rca_ptr);
    if (!rca || rca->drivers.empty()) return;
    LogicVal lval = engine->evaluator.eval_expr(rca->drivers[0].rhs, rca->drivers[0].scope);
    size_t target_net_id = rca->target.net_id;
    if (target_net_id >= engine->netlist.size()) return;
    if (lval.width != rca->target.width || lval.is_signed != engine->netlist[target_net_id].is_signed) {
        lval = LogicOps::cast_width(lval, rca->target.width, engine->netlist[target_net_id].is_signed);
    }
    size_t canon_id = engine->get_canonical_net_id(target_net_id);
    auto& sched = engine->scheduler;
    LogicVal cur = engine->evaluator.read_slice(rca->target);
    if (lval != cur) {
        engine->evaluator.write_slice(rca->target, lval);
        sync_net_to_native(target_net_id, engine->netlist[target_net_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        if (canon_id != target_net_id && canon_id < engine->netlist.size()) {
            sync_net_to_native(canon_id, engine->netlist[canon_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        }
        if (canon_id < engine->alias_members.size()) {
            for (size_t other_id : engine->alias_members[canon_id]) {
                if (other_id != target_net_id && other_id < engine->netlist.size()) {
                    sync_net_to_native(other_id, engine->netlist[other_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
            }
        }
        sched.notify_net_changed(canon_id);
    }
}

void StratifiedScheduler::ast_write_net_u64(uint32_t net_id, uint64_t val) {
    if (net_id >= engine.netlist.size()) return;
    size_t canon_id = engine.get_canonical_net_id(net_id);
    uint32_t w = engine.netlist[net_id].width;
    bool s = engine.netlist[net_id].is_signed;
    uint64_t mask = (w >= 64) ? ~0ULL : ((w == 0) ? 0ULL : ((1ULL << w) - 1ULL));
    uint64_t masked = val & mask;
    const auto& cur_v = engine.netlist[canon_id].value;
    if (w <= 64 && cur_v.width == w && cur_v.is_signed == s && cur_v.bval == 0 && cur_v.wide_bval.empty()) {
        if (cur_v.aval == masked) return;
        auto set_fast = [&](size_t id) {
            auto& n = engine.netlist[id];
            if (n.value.width == w && n.value.is_signed == s && n.value.wide_aval.empty() && n.value.wide_bval.empty()) {
                n.prev_value.aval = n.value.aval;
                n.prev_value.bval = n.value.bval;
                n.prev_value.width = n.value.width;
                n.value.aval = masked;
                n.value.bval = 0ULL;
                n.modified = true;
                n.change_counter++;
                Net::global_net_change_count++;
                n.changed_in_current_sim_time = true;
            } else {
                n.set(LogicVal(w, masked, 0ULL, s));
            }
            if (id < native_nets_u64.size()) {
                native_nets_u64[id] = masked;
                native_nets_bval[id] = 0ULL;
                native_bval_mask[id] = 0;
            }
        };
        set_fast(net_id);
        if (canon_id != net_id && canon_id < engine.netlist.size()) set_fast(canon_id);
        if (canon_id < engine.alias_members.size()) {
            for (size_t other_id : engine.alias_members[canon_id]) {
                if (other_id != net_id && other_id < engine.netlist.size()) set_fast(other_id);
            }
        }
        notify_net_changed(canon_id);
        return;
    }
    LogicVal lval(w, masked, 0ULL, s);
    if (lval != cur_v) {
        engine.netlist[net_id].set(lval);
        sync_net_to_native(net_id, engine.netlist[net_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
        if (canon_id != net_id && canon_id < engine.netlist.size()) {
            engine.netlist[canon_id].set(lval);
            sync_net_to_native(canon_id, engine.netlist[canon_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
        }
        if (canon_id < engine.alias_members.size()) {
            for (size_t other_id : engine.alias_members[canon_id]) {
                if (other_id != net_id && other_id < engine.netlist.size()) {
                    engine.netlist[other_id].set(lval);
                    sync_net_to_native(other_id, engine.netlist[other_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                }
            }
        }
        notify_net_changed(canon_id);
    }
}

void StratifiedScheduler::cas_ast_write_wide_fill(void* eng, uint32_t net_id, uint64_t fill_word) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size()) return;
    size_t canon_id = engine->get_canonical_net_id(net_id);
    uint32_t w = engine->netlist[net_id].width;
    bool s = engine->netlist[net_id].is_signed;
    if (w == 0) return;
    if (w > 64) {
        const LogicVal& cur = engine->netlist[canon_id].value;
        size_t nw = (w + 63U) >> 6U;
        if (cur.width == w && cur.is_signed == s && cur.wide_aval.size() >= nw && cur.wide_bval.size() >= nw) {
            uint32_t rem = w & 63U;
            uint64_t last_m = (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);
            bool same = true;
            for (size_t k = 0; k < nw; ++k) {
                uint64_t m = (k + 1 == nw) ? last_m : ~0ULL;
                if (cur.wide_bval[k] != 0ULL || cur.wide_aval[k] != (fill_word & m)) { same = false; break; }
            }
            if (same) return;
        }
    } else {
        const LogicVal& cur = engine->netlist[canon_id].value;
        uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
        if (cur.width == w && cur.is_signed == s && cur.bval == 0ULL && cur.wide_bval.empty() && cur.aval == (fill_word & mask)) return;
    }
    LogicVal lval(w, fill_word, 0ULL, s);
    if (w > 64) {
        size_t nw = (w + 63) / 64;
        lval.wide_aval.assign(nw, fill_word);
        lval.wide_bval.assign(nw, 0ULL);
        uint32_t rem = w & 63U;
        if (rem != 0) lval.wide_aval.back() &= ((1ULL << rem) - 1ULL);
        lval.aval = lval.wide_aval[0];
        lval.bval = 0ULL;
    } else {
        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
        lval.aval = fill_word & mask;
    }
    if (lval != engine->netlist[canon_id].value) {
        auto& sched = engine->scheduler;
        engine->netlist[net_id].set(lval);
        sync_net_to_native(net_id, engine->netlist[net_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        if (canon_id != net_id && canon_id < engine->netlist.size()) {
            engine->netlist[canon_id].set(lval);
            sync_net_to_native(canon_id, engine->netlist[canon_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        }
        if (canon_id < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[canon_id]) {
                if (oid != net_id && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(lval);
                    sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
            }
        }
        sched.notify_net_changed(canon_id);
    }
}

void StratifiedScheduler::cas_ast_copy_wide_net(void* eng, uint32_t dst_id, uint32_t src_id) {
    Engine* engine = static_cast<Engine*>(eng);
    if (dst_id >= engine->netlist.size() || src_id >= engine->netlist.size()) return;
    size_t src_canon = engine->get_canonical_net_id(src_id);
    size_t dst_canon = engine->get_canonical_net_id(dst_id);
    uint32_t w = engine->netlist[dst_id].width;
    bool s = engine->netlist[dst_id].is_signed;
    LogicVal lval = engine->netlist[src_canon].value;
    if (lval.width != w || lval.is_signed != s) {
        lval = LogicOps::cast_width(lval, w, s);
    }
    if (lval != engine->netlist[dst_canon].value) {
        auto& sched = engine->scheduler;
        engine->netlist[dst_id].set(lval);
        sync_net_to_native(dst_id, engine->netlist[dst_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        if (dst_canon != dst_id && dst_canon < engine->netlist.size()) {
            engine->netlist[dst_canon].set(lval);
            sync_net_to_native(dst_canon, engine->netlist[dst_canon], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        }
        if (dst_canon < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[dst_canon]) {
                if (oid != dst_id && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(lval);
                    sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
            }
        }
        sched.notify_net_changed(dst_canon);
    }
}

void StratifiedScheduler::cas_ast_write_wide_words(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || !words) return;
    size_t canon_id = engine->get_canonical_net_id(net_id);
    uint32_t tot_w = engine->netlist[canon_id].width;
    if (tot_w == 0 || lsb >= tot_w) return;
    uint32_t eff_w = std::min(width, tot_w - lsb);
    if (tot_w <= 64) {
        uint64_t m = (eff_w >= 64) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        uint64_t v = words[0] & m;
        LogicVal& cv = engine->netlist[canon_id].value;
        if (cv.bval == 0 && cv.wide_bval.empty() && ((cv.aval >> lsb) & m) == v) return;
        uint64_t next = (cv.aval & ~(m << lsb)) | (v << lsb);
        engine->scheduler.ast_write_net_u64(net_id, next);
        return;
    }
    LogicVal& cv = engine->netlist[canon_id].value;
    size_t tot_nw = (tot_w + 63U) >> 6U;
    size_t eff_nw = (eff_w + 63U) >> 6U;
    if ((lsb & 63U) == 0U && cv.wide_aval.size() >= tot_nw && cv.wide_bval.size() >= tot_nw) {
        size_t w0 = lsb >> 6U;
        bool same = true;
        for (size_t k = 0; k < eff_nw; ++k) {
            uint32_t cw = (k + 1 == eff_nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            if ((cv.wide_bval[w0 + k] & m) != 0ULL || (cv.wide_aval[w0 + k] & m) != (words[k] & m)) {
                same = false;
                break;
            }
        }
        if (same) return;
        for (size_t k = 0; k < eff_nw; ++k) {
            uint32_t cw = (k + 1 == eff_nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            cv.wide_aval[w0 + k] = (cv.wide_aval[w0 + k] & ~m) | (words[k] & m);
            cv.wide_bval[w0 + k] &= ~m;
        }
        cv.aval = cv.wide_aval[0];
        cv.bval = cv.wide_bval[0];
    } else {
        bool same = (cv.wide_aval.size() >= tot_nw && cv.wide_bval.size() >= tot_nw);
        if (same) {
            for (uint32_t b = 0; b < eff_w; ++b) {
                uint64_t bit = (words[b >> 6U] >> (b & 63U)) & 1ULL;
                uint32_t db = lsb + b;
                uint32_t dw = db >> 6U;
                uint32_t bo = db & 63U;
                if (((cv.wide_bval[dw] >> bo) & 1ULL) != 0ULL || ((cv.wide_aval[dw] >> bo) & 1ULL) != bit) {
                    same = false;
                    break;
                }
            }
            if (same) return;
        }
        if (cv.wide_aval.size() < tot_nw) { cv.wide_aval.resize(tot_nw, 0ULL); cv.wide_aval[0] = cv.aval; }
        if (cv.wide_bval.size() < tot_nw) { cv.wide_bval.resize(tot_nw, 0ULL); cv.wide_bval[0] = cv.bval; }
        for (uint32_t b = 0; b < eff_w; ++b) {
            uint64_t bit = (words[b >> 6U] >> (b & 63U)) & 1ULL;
            uint32_t db = lsb + b;
            uint32_t dw = db >> 6U;
            uint64_t dm = 1ULL << (db & 63U);
            cv.wide_aval[dw] = (cv.wide_aval[dw] & ~dm) | (bit << (db & 63U));
            cv.wide_bval[dw] &= ~dm;
        }
        cv.aval = cv.wide_aval[0];
        cv.bval = cv.wide_bval[0];
    }
    auto& sched = engine->scheduler;
    size_t w0_ch = lsb >> 6U;
    size_t nw_ch = ((lsb + eff_w + 63U) >> 6U) - w0_ch;
    sync_wide_words_inplace(engine, sched, canon_id, net_id, w0_ch, nw_ch, cv);
    sched.notify_net_changed(canon_id);
}

uint64_t StratifiedScheduler::cas_ast_read_huge_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t* out_bval) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || width > 64) {
        if (out_bval) *out_bval = ~0ULL;
        return 0ULL;
    }
    size_t canon_id = engine->get_canonical_net_id(net_id);
    const LogicVal& v = engine->netlist[canon_id].value;
    uint64_t mask = (width >= 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
    if (v.width <= 64) {
        uint64_t a = (lsb < 64) ? ((v.aval >> lsb) & mask) : 0ULL;
        uint64_t b = (lsb < 64) ? ((v.bval >> lsb) & mask) : 0ULL;
        if (out_bval) *out_bval = b;
        return a;
    }
    uint32_t wi = lsb >> 6U;
    uint32_t bo = lsb & 63U;
    uint64_t a = (wi < v.wide_aval.size()) ? (v.wide_aval[wi] >> bo) : 0ULL;
    uint64_t b = (wi < v.wide_bval.size()) ? (v.wide_bval[wi] >> bo) : 0ULL;
    if (bo + width > 64U) {
        uint32_t sh = 64U - bo;
        if (wi + 1U < v.wide_aval.size()) a |= (v.wide_aval[wi + 1U] << sh);
        if (wi + 1U < v.wide_bval.size()) b |= (v.wide_bval[wi + 1U] << sh);
    }
    if (out_bval) *out_bval = b & mask;
    return a & mask;
}

void StratifiedScheduler::cas_ast_write_huge_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || !aval_words) return;
    size_t canon_id = engine->get_canonical_net_id(net_id);
    uint32_t tot_w = engine->netlist[canon_id].width;
    if (tot_w == 0 || lsb >= tot_w) return;
    uint32_t eff_w = std::min(width, tot_w - lsb);
    size_t tot_nw = (tot_w + 63U) / 64U;
    LogicVal& cur = engine->netlist[canon_id].value;
    if (tot_w > 64) {
        if (cur.wide_aval.size() < tot_nw) {
            cur.wide_aval.resize(tot_nw, 0ULL);
            cur.wide_aval[0] = cur.aval;
        }
        if (cur.wide_bval.size() < tot_nw) {
            cur.wide_bval.resize(tot_nw, 0ULL);
            cur.wide_bval[0] = cur.bval;
        }
        bool diff = false;
        if ((lsb & 63U) == 0U) {
            uint32_t base_w = lsb >> 6U;
            uint32_t nw = (eff_w + 63U) >> 6U;
            for (uint32_t k = 0; k < nw; ++k) {
                uint64_t m = (k + 1U == nw && (eff_w & 63U) != 0U) ? ((1ULL << (eff_w & 63U)) - 1ULL) : ~0ULL;
                uint64_t na = aval_words[k] & m;
                uint64_t nb = bval_words ? (bval_words[k] & m) : 0ULL;
                if ((cur.wide_aval[base_w + k] & m) != na || (cur.wide_bval[base_w + k] & m) != nb) {
                    diff = true;
                    cur.wide_aval[base_w + k] = (cur.wide_aval[base_w + k] & ~m) | na;
                    cur.wide_bval[base_w + k] = (cur.wide_bval[base_w + k] & ~m) | nb;
                }
            }
        } else {
            for (uint32_t b = 0; b < eff_w; ++b) {
                uint64_t abit = (aval_words[b >> 6U] >> (b & 63U)) & 1ULL;
                uint64_t bbit = bval_words ? ((bval_words[b >> 6U] >> (b & 63U)) & 1ULL) : 0ULL;
                uint32_t db = lsb + b;
                uint32_t dw = db >> 6U;
                uint64_t dm = 1ULL << (db & 63U);
                uint64_t oa = (cur.wide_aval[dw] >> (db & 63U)) & 1ULL;
                uint64_t ob = (cur.wide_bval[dw] >> (db & 63U)) & 1ULL;
                if (oa != abit || ob != bbit) {
                    diff = true;
                    cur.wide_aval[dw] = (cur.wide_aval[dw] & ~dm) | (abit << (db & 63U));
                    cur.wide_bval[dw] = (cur.wide_bval[dw] & ~dm) | (bbit << (db & 63U));
                }
            }
        }
        if (!diff) return;
        cur.aval = cur.wide_aval[0];
        cur.bval = cur.wide_bval[0];
        if (net_id != canon_id && net_id < engine->netlist.size()) {
            engine->netlist[net_id].set(cur);
        }
        if (canon_id < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[canon_id]) {
                if (oid != canon_id && oid != net_id && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(cur);
                }
            }
        }
        engine->scheduler.notify_net_changed(canon_id);
    } else {
        uint64_t tot_mask = (tot_w >= 64U) ? ~0ULL : ((1ULL << tot_w) - 1ULL);
        uint64_t eff_mask = (eff_w >= 64U) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        uint64_t na = ((aval_words[0] & eff_mask) << lsb) & tot_mask;
        uint64_t nb = (bval_words ? ((bval_words[0] & eff_mask) << lsb) : 0ULL) & tot_mask;
        uint64_t smask = (eff_mask << lsb) & tot_mask;
        uint64_t oa = (cur.aval & ~smask) | na;
        uint64_t ob = (cur.bval & ~smask) | nb;
        if (cur.aval != oa || cur.bval != ob) {
            LogicVal nv(tot_w);
            nv.aval = oa;
            nv.bval = ob;
            engine->netlist[canon_id].set(nv);
            if (net_id != canon_id && net_id < engine->netlist.size()) {
                engine->netlist[net_id].set(nv);
            }
            if (canon_id < engine->alias_members.size()) {
                for (size_t oid : engine->alias_members[canon_id]) {
                    if (oid != canon_id && oid != net_id && oid < engine->netlist.size()) {
                        engine->netlist[oid].set(nv);
                    }
                }
            }
            engine->scheduler.notify_net_changed(canon_id);
        }
    }
}

uint64_t StratifiedScheduler::cas_ast_read_mem_u64(void*, void* mem_ptr, int64_t idx, uint64_t* out_bval) {
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx)) {
        if (out_bval) *out_bval = ~0ULL;
        return 0ULL;
    }
    size_t off = m->to_word_offset(idx);
    LogicVal lv = m->get_raw_word(off);
    if (out_bval) *out_bval = lv.bval;
    return lv.aval;
}

uint64_t StratifiedScheduler::cas_ast_read_mem_word(void* mem_ptr, int64_t idx, uint32_t word_idx, uint64_t* out_bval) {
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx)) {
        if (out_bval) *out_bval = ~0ULL;
        return 0ULL;
    }
    size_t off = m->to_word_offset(idx);
    if (off >= m->words.size()) {
        if (out_bval) *out_bval = ~0ULL;
        return 0ULL;
    }
    const LogicVal& lv = m->words[off];
    if (lv.width <= 64) {
        if (word_idx > 0) {
            if (out_bval) *out_bval = 0ULL;
            return 0ULL;
        }
        if (out_bval) *out_bval = lv.bval;
        return lv.aval;
    }
    if (word_idx >= lv.wide_aval.size()) {
        if (out_bval) *out_bval = 0ULL;
        return 0ULL;
    }
    if (out_bval) *out_bval = (word_idx < lv.wide_bval.size()) ? lv.wide_bval[word_idx] : 0ULL;
    return lv.wide_aval[word_idx];
}

void StratifiedScheduler::cas_ast_write_mem_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx)) return;
    size_t off = m->to_word_offset(idx);
    LogicVal old_v = m->get_raw_word(off);
    LogicVal nv = LogicVal::from_u64_2state(val, m->word_width, false);
    if (nv != old_v) {
        m->set_raw_word(off, nv);
        if (mem_name && mem_name[0]) engine->scheduler.notify_mem_changed(mem_name);
    }
}

void StratifiedScheduler::cas_ast_write_mem_slice_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || width == 0 || width > 64 || lsb >= m->word_width) return;
    size_t off = m->to_word_offset(idx);
    LogicVal cur = m->get_raw_word(off);
    LogicVal nv = cur;
    nv.deposit_slice(lsb, std::min(width, m->word_width - lsb), LogicVal::from_u64_2state(val, width, false));
    if (nv != cur) {
        m->set_raw_word(off, nv);
        if (mem_name && mem_name[0]) engine->scheduler.notify_mem_changed(mem_name);
    }
}

void StratifiedScheduler::cas_ast_write_mem_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || width == 0 || !words) return;
    size_t off = m->to_word_offset(idx);
    uint32_t tot_w = m->word_width;
    if (tot_w == 0) return;
    uint32_t eff_w = std::min(width, tot_w);
    size_t nw = (eff_w + 63U) >> 6U;
    if (off < m->words.size() && m->words[off].width == tot_w && tot_w > 64 &&
        m->words[off].wide_aval.size() >= nw && m->words[off].wide_bval.size() >= nw) {
        const LogicVal& cur = m->words[off];
        bool same = true;
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            if ((cur.wide_bval[k] & mask) != 0ULL || (cur.wide_aval[k] & mask) != (words[k] & mask)) {
                same = false;
                break;
            }
        }
        if (same) return;
    }
    LogicVal nv(tot_w, 0ULL, 0ULL, false);
    if (tot_w <= 64) {
        uint64_t mask = (eff_w >= 64U) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        nv.aval = words[0] & mask;
    } else {
        size_t tot_nw = (tot_w + 63U) >> 6U;
        nv.wide_aval.assign(tot_nw, 0ULL);
        nv.wide_bval.assign(tot_nw, 0ULL);
        for (size_t k = 0; k < nw && k < tot_nw; ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            nv.wide_aval[k] = words[k] & mask;
        }
        nv.aval = nv.wide_aval[0];
    }
    if (off >= m->words.size() || nv != m->words[off]) {
        m->set_raw_word(off, nv);
        if (mem_name && mem_name[0]) engine->scheduler.notify_mem_changed(mem_name);
    }
}

void StratifiedScheduler::cas_ast_copy_mem(void* eng, void* dst_mem, const char* dst_name, void* src_mem) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* dm = static_cast<MemoryArray*>(dst_mem);
    MemoryArray* sm = static_cast<MemoryArray*>(src_mem);
    if (!dm || !sm || dm == sm || dm->words.size() != sm->words.size()) return;
    bool diff = false;
    for (size_t i = 0; i < dm->words.size(); ++i) {
        if (dm->words[i] != sm->words[i]) {
            dm->words[i] = sm->words[i];
            diff = true;
        }
    }
    if (diff) {
        dm->change_counter++;
        if (dst_name && dst_name[0]) engine->scheduler.notify_mem_changed(dst_name);
    }
}

void StratifiedScheduler::cas_ast_write_mem_slice_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || width == 0 || !words || lsb >= m->word_width) return;
    size_t off = m->to_word_offset(idx);
    uint32_t eff_w = std::min(width, m->word_width - lsb);
    LogicVal cur = m->get_raw_word(off);
    LogicVal src(eff_w, 0ULL, 0ULL, false);
    if (eff_w <= 64) {
        uint64_t mask = (eff_w >= 64U) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        src.aval = words[0] & mask;
    } else {
        size_t nw = (eff_w + 63U) >> 6U;
        src.wide_aval.assign(nw, 0ULL);
        src.wide_bval.assign(nw, 0ULL);
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            src.wide_aval[k] = words[k] & mask;
        }
        src.aval = src.wide_aval[0];
    }
    LogicVal nv = cur;
    nv.deposit_slice(lsb, eff_w, src);
    if (nv != cur) {
        m->set_raw_word(off, nv);
        if (mem_name && mem_name[0]) engine->scheduler.notify_mem_changed(mem_name);
    }
}

void StratifiedScheduler::cas_ast_fill_mem(void* eng, void* mem_ptr, const char* mem_name, uint64_t fill_word) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m) return;
    uint32_t w = m->word_width;
    if (w == 0) return;
    LogicVal fv(w, 0ULL, 0ULL, false);
    if (w <= 64) {
        uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
        fv.aval = fill_word & mask;
    } else {
        size_t nw = (w + 63U) >> 6U;
        fv.wide_aval.assign(nw, fill_word);
        fv.wide_bval.assign(nw, 0ULL);
        uint32_t rem = w & 63U;
        if (rem != 0) fv.wide_aval.back() &= ((1ULL << rem) - 1ULL);
        fv.aval = fv.wide_aval[0];
    }
    bool diff = false;
    for (size_t i = 0; i < m->words.size(); ++i) {
        if (m->words[i] != fv) {
            m->words[i] = fv;
            diff = true;
        }
    }
    if (diff) {
        m->change_counter++;
        if (mem_name && mem_name[0]) engine->scheduler.notify_mem_changed(mem_name);
    }
}

void StratifiedScheduler::cas_ast_copy_huge_slice(void* eng, uint32_t dst_id, uint32_t dst_lsb, uint32_t width, uint32_t src_id) {
    Engine* engine = static_cast<Engine*>(eng);
    if (dst_id >= engine->netlist.size() || src_id >= engine->netlist.size() || width == 0) return;
    size_t dst_canon = engine->get_canonical_net_id(dst_id);
    size_t src_canon = engine->get_canonical_net_id(src_id);
    const LogicVal& sv = engine->netlist[src_canon].value;
    LogicVal& cur = engine->netlist[dst_canon].value;
    if (dst_lsb >= cur.width) return;
    uint32_t eff_w = std::min(width, cur.width - dst_lsb);
    if (cur.width <= 64 || sv.width <= 64) {
        LogicVal nv = cur;
        nv.deposit_slice(dst_lsb, eff_w, sv);
        if (nv != cur) {
            cur = std::move(nv);
            auto& sched = engine->scheduler;
            sync_net_to_native(dst_canon, engine->netlist[dst_canon], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
            if (dst_id != dst_canon) {
                engine->netlist[dst_id].set(cur);
                sync_net_to_native(dst_id, engine->netlist[dst_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
            }
            if (dst_canon < engine->alias_members.size()) {
                for (size_t oid : engine->alias_members[dst_canon]) {
                    if (oid != dst_canon && oid != dst_id && oid < engine->netlist.size()) {
                        engine->netlist[oid].set(cur);
                        sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                    }
                }
            }
            sched.notify_net_changed(dst_canon);
        }
        return;
    }
    size_t dnw = (cur.width + 63U) >> 6U;
    if (cur.wide_aval.size() < dnw) cur.wide_aval.resize(dnw, 0ULL);
    if (cur.wide_bval.size() < dnw) cur.wide_bval.resize(dnw, 0ULL);
    bool diff = false;
    if ((dst_lsb & 63U) == 0) {
        uint32_t base_w = dst_lsb >> 6U;
        uint32_t nw = (eff_w + 63U) >> 6U;
        for (uint32_t k = 0; k < nw && base_w + k < cur.wide_aval.size(); ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            uint64_t sa = (k < sv.wide_aval.size()) ? (sv.wide_aval[k] & m) : 0ULL;
            uint64_t sb = (k < sv.wide_bval.size()) ? (sv.wide_bval[k] & m) : 0ULL;
            if ((cur.wide_aval[base_w + k] & m) != sa || (cur.wide_bval[base_w + k] & m) != sb) {
                diff = true;
                cur.wide_aval[base_w + k] = (cur.wide_aval[base_w + k] & ~m) | sa;
                cur.wide_bval[base_w + k] = (cur.wide_bval[base_w + k] & ~m) | sb;
            }
        }
    } else {
        for (uint32_t b = 0; b < eff_w; ++b) {
            uint32_t sw = b >> 6U;
            uint64_t sa = (sw < sv.wide_aval.size()) ? ((sv.wide_aval[sw] >> (b & 63U)) & 1ULL) : 0ULL;
            uint64_t sb = (sw < sv.wide_bval.size()) ? ((sv.wide_bval[sw] >> (b & 63U)) & 1ULL) : 0ULL;
            uint32_t db = dst_lsb + b;
            uint32_t dw = db >> 6U;
            uint64_t dm = 1ULL << (db & 63U);
            if (((cur.wide_aval[dw] >> (db & 63U)) & 1ULL) != sa || ((cur.wide_bval[dw] >> (db & 63U)) & 1ULL) != sb) {
                diff = true;
                cur.wide_aval[dw] = (cur.wide_aval[dw] & ~dm) | (sa << (db & 63U));
                cur.wide_bval[dw] = (cur.wide_bval[dw] & ~dm) | (sb << (db & 63U));
            }
        }
    }
    if (!diff) return;
    cur.aval = cur.wide_aval[0];
    cur.bval = cur.wide_bval[0];
    auto& sched = engine->scheduler;
    if (dst_id != dst_canon && dst_id < engine->netlist.size()) engine->netlist[dst_id].set(cur);
    if (dst_canon < engine->alias_members.size()) {
        for (size_t oid : engine->alias_members[dst_canon]) {
            if (oid != dst_canon && oid != dst_id && oid < engine->netlist.size()) engine->netlist[oid].set(cur);
        }
    }
    sched.notify_net_changed(dst_canon);
}

void StratifiedScheduler::cas_ast_nba_net_u64(void* eng, uint32_t net_id, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size()) return;
    uint32_t w = engine->netlist[net_id].width;
    bool s = engine->netlist[net_id].is_signed;
    if (w == 0) return;
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    if (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen) {
        const LogicVal& cur = engine->netlist[cid].value;
        uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
        uint64_t nv = val & mask;
        if (w <= 64 && cur.width == w && cur.is_signed == s && cur.bval == 0ULL && cur.aval == nv) return;
    }
    sched.queue_nba(net_id, LogicVal::from_u64_2state(val, w, s));
}

void StratifiedScheduler::cas_ast_nba_net_slice_u64(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || width > 64) return;
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    if (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen) {
        const LogicVal& cur = engine->netlist[cid].value;
        uint64_t mask = (width >= 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
        uint64_t nv = val & mask;
        if (cur.width <= 64 && lsb + width <= 64 && ((cur.bval >> lsb) & mask) == 0ULL && ((cur.aval >> lsb) & mask) == nv) return;
        if (cur.width > 64 && (lsb & 63U) + width <= 64) {
            uint32_t wi = lsb >> 6U, bo = lsb & 63U;
            if (wi < cur.wide_aval.size() && wi < cur.wide_bval.size() &&
                ((cur.wide_bval[wi] >> bo) & mask) == 0ULL && ((cur.wide_aval[wi] >> bo) & mask) == nv) return;
        }
    }
    sched.queue_nba(net_id, LogicVal::from_u64_2state(val, width, false), lsb, width, true);
}

void StratifiedScheduler::cas_ast_nba_net_slice_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, uint64_t aval, uint64_t bval) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || width > 64) return;
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    uint64_t mask = (width >= 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
    uint64_t na = aval & mask, nb = bval & mask;
    if (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen) {
        const LogicVal& cur = engine->netlist[cid].value;
        if (cur.width <= 64 && lsb + width <= 64 && ((cur.aval >> lsb) & mask) == na && ((cur.bval >> lsb) & mask) == nb) return;
        if (cur.width > 64 && (lsb & 63U) + width <= 64) {
            uint32_t wi = lsb >> 6U, bo = lsb & 63U;
            if (wi < cur.wide_aval.size() && wi < cur.wide_bval.size() &&
                ((cur.wide_aval[wi] >> bo) & mask) == na && ((cur.wide_bval[wi] >> bo) & mask) == nb) return;
        }
    }
    LogicVal lv(width, na, nb, false);
    sched.queue_nba(net_id, lv, lsb, width, true);
}

void StratifiedScheduler::cas_ast_nba_wide_fill(void* eng, uint32_t net_id, uint64_t fill_word) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size()) return;
    uint32_t w = engine->netlist[net_id].width;
    bool s = engine->netlist[net_id].is_signed;
    if (w == 0) return;
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    if (w > 64 && (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen)) {
        const LogicVal& cur = engine->netlist[cid].value;
        size_t nw = (w + 63U) >> 6U;
        if (cur.width == w && cur.is_signed == s && cur.wide_aval.size() >= nw && cur.wide_bval.size() >= nw) {
            uint32_t rem = w & 63U;
            uint64_t last_m = (rem == 0) ? ~0ULL : ((1ULL << rem) - 1ULL);
            bool same = true;
            for (size_t k = 0; k < nw; ++k) {
                uint64_t m = (k + 1 == nw) ? last_m : ~0ULL;
                if (cur.wide_bval[k] != 0ULL || cur.wide_aval[k] != (fill_word & m)) { same = false; break; }
            }
            if (same) return;
        }
    }
    LogicVal lval(w, fill_word, 0ULL, s);
    if (w > 64) {
        size_t nw = (w + 63U) >> 6U;
        lval.wide_aval.assign(nw, fill_word);
        lval.wide_bval.assign(nw, 0ULL);
        uint32_t rem = w & 63U;
        if (rem != 0) lval.wide_aval.back() &= ((1ULL << rem) - 1ULL);
        lval.aval = lval.wide_aval[0];
    } else {
        uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
        lval.aval = fill_word & mask;
    }
    sched.queue_nba(net_id, lval);
}

void StratifiedScheduler::cas_ast_nba_copy_wide_net(void* eng, uint32_t dst_id, uint32_t src_id) {
    Engine* engine = static_cast<Engine*>(eng);
    if (dst_id >= engine->netlist.size() || src_id >= engine->netlist.size()) return;
    size_t src_canon = engine->get_canonical_net_id(src_id);
    uint32_t w = engine->netlist[dst_id].width;
    bool s = engine->netlist[dst_id].is_signed;
    auto& sched = engine->scheduler;
    size_t d_cid = (dst_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[dst_id] : dst_id;
    const LogicVal& src_lv = engine->netlist[src_canon].value;
    if ((d_cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[d_cid] != sched.nba_gen) &&
        src_lv.width == w && src_lv.is_signed == s && engine->netlist[d_cid].value == src_lv) {
        return;
    }
    LogicVal lval = src_lv;
    if (lval.width != w || lval.is_signed != s) {
        lval = LogicOps::cast_width(lval, w, s);
    }
    sched.queue_nba(dst_id, lval);
}

void StratifiedScheduler::cas_ast_nba_wide_words(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || !words) return;
    uint32_t tw = engine->netlist[net_id].width;
    bool is_slice = (lsb != 0 || width != tw);
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    if (!is_slice && width > 64 && (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen)) {
        const LogicVal& cur = engine->netlist[cid].value;
        size_t nw = (width + 63U) >> 6U;
        if (cur.width == width && cur.wide_aval.size() >= nw && cur.wide_bval.size() >= nw) {
            bool same = true;
            for (size_t k = 0; k < nw; ++k) {
                uint32_t cw = (k + 1 == nw && (width & 63U) != 0U) ? (width & 63U) : 64U;
                uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                if (cur.wide_bval[k] != 0ULL || cur.wide_aval[k] != (words[k] & mask)) { same = false; break; }
            }
            if (same) return;
        }
    }
    LogicVal lval(width, 0ULL, 0ULL, is_slice ? false : engine->netlist[net_id].is_signed);
    if (width <= 64) {
        uint64_t mask = (width >= 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
        lval.aval = words[0] & mask;
    } else {
        size_t nw = (width + 63U) >> 6U;
        lval.wide_aval.assign(nw, 0ULL);
        lval.wide_bval.assign(nw, 0ULL);
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (width & 63U) != 0U) ? (width & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            lval.wide_aval[k] = words[k] & mask;
        }
        lval.aval = lval.wide_aval[0];
    }
    sched.queue_nba(net_id, lval, lsb, width, is_slice);
}

void StratifiedScheduler::cas_ast_nba_wide_words_4s(void* eng, uint32_t net_id, uint32_t lsb, uint32_t width, const uint64_t* aval_words, const uint64_t* bval_words) {
    Engine* engine = static_cast<Engine*>(eng);
    if (net_id >= engine->netlist.size() || width == 0 || !aval_words || !bval_words) return;
    uint32_t tw = engine->netlist[net_id].width;
    bool is_slice = (lsb != 0 || width != tw);
    auto& sched = engine->scheduler;
    size_t cid = (net_id < engine->canonical_net_map.size()) ? engine->canonical_net_map[net_id] : net_id;
    if (!is_slice && width > 64 && (cid >= sched.nba_queued_gen.size() || sched.nba_queued_gen[cid] != sched.nba_gen)) {
        const LogicVal& cur = engine->netlist[cid].value;
        size_t nw = (width + 63U) >> 6U;
        if (cur.width == width && cur.wide_aval.size() >= nw && cur.wide_bval.size() >= nw) {
            bool same = true;
            for (size_t k = 0; k < nw; ++k) {
                uint32_t cw = (k + 1 == nw && (width & 63U) != 0U) ? (width & 63U) : 64U;
                uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                if (cur.wide_aval[k] != (aval_words[k] & mask) || cur.wide_bval[k] != (bval_words[k] & mask)) { same = false; break; }
            }
            if (same) return;
        }
    }
    LogicVal lval(width, 0ULL, 0ULL, is_slice ? false : engine->netlist[net_id].is_signed);
    if (width <= 64) {
        uint64_t mask = (width >= 64U) ? ~0ULL : ((1ULL << width) - 1ULL);
        lval.aval = aval_words[0] & mask;
        lval.bval = bval_words[0] & mask;
    } else {
        size_t nw = (width + 63U) >> 6U;
        lval.wide_aval.assign(nw, 0ULL);
        lval.wide_bval.assign(nw, 0ULL);
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (width & 63U) != 0U) ? (width & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            lval.wide_aval[k] = aval_words[k] & mask;
            lval.wide_bval[k] = bval_words[k] & mask;
        }
        lval.aval = lval.wide_aval[0];
        lval.bval = lval.wide_bval[0];
    }
    sched.queue_nba(net_id, lval, lsb, width, is_slice);
}

void StratifiedScheduler::cas_ast_nba_mem_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || !mem_name || !mem_name[0]) return;
    engine->scheduler.queue_nba_mem(mem_name, idx, LogicVal::from_u64_2state(val, m->word_width, false));
}

void StratifiedScheduler::cas_ast_nba_mem_slice_u64(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, uint64_t val) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || !mem_name || !mem_name[0] || width == 0 || width > 64 || lsb >= m->word_width) return;
    uint32_t eff_w = std::min(width, m->word_width - lsb);
    engine->scheduler.queue_nba_mem(mem_name, idx, LogicVal::from_u64_2state(val, eff_w, false), lsb, eff_w, true);
}

void StratifiedScheduler::cas_ast_nba_mem_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || !mem_name || !mem_name[0] || width == 0 || !words) return;
    uint32_t eff_w = std::min(width, m->word_width);
    if (eff_w == 0) return;
    LogicVal lval(eff_w, 0ULL, 0ULL, false);
    if (eff_w <= 64) {
        uint64_t mask = (eff_w >= 64U) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        lval.aval = words[0] & mask;
    } else {
        size_t nw = (eff_w + 63U) >> 6U;
        lval.wide_aval.assign(nw, 0ULL);
        lval.wide_bval.assign(nw, 0ULL);
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            lval.wide_aval[k] = words[k] & mask;
        }
        lval.aval = lval.wide_aval[0];
    }
    engine->scheduler.queue_nba_mem(mem_name, idx, lval);
}

void StratifiedScheduler::cas_ast_nba_mem_slice_words(void* eng, void* mem_ptr, const char* mem_name, int64_t idx, uint32_t lsb, uint32_t width, const uint64_t* words) {
    Engine* engine = static_cast<Engine*>(eng);
    MemoryArray* m = static_cast<MemoryArray*>(mem_ptr);
    if (!m || !m->is_valid_index(idx) || !mem_name || !mem_name[0] || width == 0 || !words || lsb >= m->word_width) return;
    uint32_t eff_w = std::min(width, m->word_width - lsb);
    LogicVal lval(eff_w, 0ULL, 0ULL, false);
    if (eff_w <= 64) {
        uint64_t mask = (eff_w >= 64U) ? ~0ULL : ((1ULL << eff_w) - 1ULL);
        lval.aval = words[0] & mask;
    } else {
        size_t nw = (eff_w + 63U) >> 6U;
        lval.wide_aval.assign(nw, 0ULL);
        lval.wide_bval.assign(nw, 0ULL);
        for (size_t k = 0; k < nw; ++k) {
            uint32_t cw = (k + 1 == nw && (eff_w & 63U) != 0U) ? (eff_w & 63U) : 64U;
            uint64_t mask = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
            lval.wide_aval[k] = words[k] & mask;
        }
        lval.aval = lval.wide_aval[0];
    }
    engine->scheduler.queue_nba_mem(mem_name, idx, lval, lsb, eff_w, true);
}

void StratifiedScheduler::bind_ast_runtime() {
    if (!native_dispatch.set_ast_runtime_fn) return;
    native_dispatch.ast_scope_cstrs.clear();
    native_dispatch.ast_scope_cstrs.reserve(native_dispatch.ast_scopes.size());
    for (const auto& s : native_dispatch.ast_scopes) {
        native_dispatch.ast_scope_cstrs.push_back(s.c_str());
    }
    native_dispatch.ast_mem_name_cstrs.clear();
    native_dispatch.ast_mem_name_cstrs.reserve(native_dispatch.ast_mem_names.size());
    for (const auto& mn : native_dispatch.ast_mem_names) {
        native_dispatch.ast_mem_name_cstrs.push_back(mn.c_str());
    }
    native_dispatch.ast_runtime.eng = static_cast<void*>(&engine);
    native_dispatch.ast_runtime.nets_u64 = native_nets_u64.data();
    native_dispatch.ast_runtime.nets_bval = native_nets_bval.data();
    native_dispatch.ast_runtime.nets_bval_mask = native_bval_mask.data();
    native_dispatch.ast_runtime.wide_aval = native_wide_aval.data();
    native_dispatch.ast_runtime.wide_bval = native_wide_bval.data();
    native_dispatch.ast_runtime.wide_slot = native_wide_slot.data();
    native_dispatch.ast_runtime.wide_words = native_wide_aval.size();
    native_dispatch.ast_runtime.exprs = native_dispatch.ast_exprs.data();
    native_dispatch.ast_runtime.stmts = native_dispatch.ast_stmts.data();
    native_dispatch.ast_runtime.scopes = native_dispatch.ast_scope_cstrs.data();
    native_dispatch.ast_runtime.eval_expr_u64 = &StratifiedScheduler::cas_ast_eval_expr_u64;
    native_dispatch.ast_runtime.write_net_u64 = &StratifiedScheduler::cas_ast_write_net_u64;
    native_dispatch.ast_runtime.write_net_slice_u64 = &StratifiedScheduler::cas_ast_write_net_slice_u64;
    native_dispatch.ast_runtime.exec_stmt = &StratifiedScheduler::cas_ast_exec_stmt;
    native_dispatch.ast_runtime.eval_rca_ast = &StratifiedScheduler::cas_ast_eval_rca;
    native_dispatch.ast_runtime.write_wide_fill = &StratifiedScheduler::cas_ast_write_wide_fill;
    native_dispatch.ast_runtime.copy_wide_net = &StratifiedScheduler::cas_ast_copy_wide_net;
    native_dispatch.ast_runtime.write_wide_words = &StratifiedScheduler::cas_ast_write_wide_words;
    native_dispatch.ast_runtime.read_huge_slice_u64 = &StratifiedScheduler::cas_ast_read_huge_slice_u64;
    native_dispatch.ast_runtime.write_huge_slice_4s = &StratifiedScheduler::cas_ast_write_huge_slice_4s;
    native_dispatch.ast_runtime.write_net_slice_4s = &StratifiedScheduler::cas_ast_write_net_slice_4s;
    native_dispatch.ast_runtime.mems = native_dispatch.ast_mems.data();
    native_dispatch.ast_runtime.mem_names = native_dispatch.ast_mem_name_cstrs.data();
    native_dispatch.ast_runtime.read_mem_u64 = &StratifiedScheduler::cas_ast_read_mem_u64;
    native_dispatch.ast_runtime.read_mem_word = &StratifiedScheduler::cas_ast_read_mem_word;
    native_dispatch.ast_runtime.write_mem_u64 = &StratifiedScheduler::cas_ast_write_mem_u64;
    native_dispatch.ast_runtime.write_mem_slice_u64 = &StratifiedScheduler::cas_ast_write_mem_slice_u64;
    native_dispatch.ast_runtime.write_mem_words = &StratifiedScheduler::cas_ast_write_mem_words;
    native_dispatch.ast_runtime.write_mem_slice_words = &StratifiedScheduler::cas_ast_write_mem_slice_words;
    native_dispatch.ast_runtime.copy_mem = &StratifiedScheduler::cas_ast_copy_mem;
    native_dispatch.ast_runtime.fill_mem = &StratifiedScheduler::cas_ast_fill_mem;
    native_dispatch.ast_runtime.copy_huge_slice = &StratifiedScheduler::cas_ast_copy_huge_slice;
    native_dispatch.ast_runtime.nba_net_u64 = &StratifiedScheduler::cas_ast_nba_net_u64;
    native_dispatch.ast_runtime.nba_net_slice_u64 = &StratifiedScheduler::cas_ast_nba_net_slice_u64;
    native_dispatch.ast_runtime.nba_net_slice_4s = &StratifiedScheduler::cas_ast_nba_net_slice_4s;
    native_dispatch.ast_runtime.nba_wide_fill = &StratifiedScheduler::cas_ast_nba_wide_fill;
    native_dispatch.ast_runtime.nba_copy_wide_net = &StratifiedScheduler::cas_ast_nba_copy_wide_net;
    native_dispatch.ast_runtime.nba_wide_words = &StratifiedScheduler::cas_ast_nba_wide_words;
    native_dispatch.ast_runtime.nba_wide_words_4s = &StratifiedScheduler::cas_ast_nba_wide_words_4s;
    native_dispatch.ast_runtime.nba_mem_u64 = &StratifiedScheduler::cas_ast_nba_mem_u64;
    native_dispatch.ast_runtime.nba_mem_slice_u64 = &StratifiedScheduler::cas_ast_nba_mem_slice_u64;
    native_dispatch.ast_runtime.nba_mem_words = &StratifiedScheduler::cas_ast_nba_mem_words;
    native_dispatch.ast_runtime.nba_mem_slice_words = &StratifiedScheduler::cas_ast_nba_mem_slice_words;
    native_dispatch.ast_runtime.sync_fp_nets = &StratifiedScheduler::cas_ast_sync_fp_nets;
    native_dispatch.ast_runtime.copy_from_huge_slice = &StratifiedScheduler::cas_ast_copy_from_huge_slice;
    native_dispatch.ast_runtime.enter_proc_ctx = &StratifiedScheduler::cas_ast_enter_proc_ctx;
    native_dispatch.ast_runtime.exit_proc_ctx = &StratifiedScheduler::cas_ast_exit_proc_ctx;
    native_dispatch.ast_runtime.set_local_u64 = &StratifiedScheduler::cas_ast_set_local_u64;
    native_dispatch.ast_runtime.get_local_u64 = &StratifiedScheduler::cas_ast_get_local_u64;
    native_dispatch.ast_runtime.exec_proc = &StratifiedScheduler::cas_ast_exec_proc;
    native_dispatch.ast_runtime.push_local_frame = &StratifiedScheduler::cas_ast_push_local_frame;
    native_dispatch.ast_runtime.pop_local_frame = &StratifiedScheduler::cas_ast_pop_local_frame;
    native_dispatch.ast_runtime.nba_queued_gen = nba_queued_gen.data();
    native_dispatch.ast_runtime.nba_gen_ptr = &nba_gen;
    native_dispatch.set_ast_runtime_fn(&native_dispatch.ast_runtime);
}

bool StratifiedScheduler::cas_ast_enter_proc_ctx(void* eng, uint32_t pid) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || pid >= engine->processes.size()) return false;
    auto& gctx = engine->evaluator.get_expr_eval().get_context();
    if (gctx.depth() > 0 || engine->processes[pid].local_ctx.depth() > 0) {
        std::swap(gctx, engine->processes[pid].local_ctx);
        return true;
    }
    return false;
}

void StratifiedScheduler::cas_ast_exit_proc_ctx(void* eng, uint32_t pid, bool swapped) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || pid >= engine->processes.size()) return;
    auto& gctx = engine->evaluator.get_expr_eval().get_context();
    if (swapped || gctx.depth() > 0) {
        std::swap(gctx, engine->processes[pid].local_ctx);
    }
}

void StratifiedScheduler::cas_ast_set_local_u64(void* eng, const char* name, uint32_t width, uint64_t val, bool is_signed, const char* type_name) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || !name) return;
    auto& ectx = engine->evaluator.get_expr_eval().get_context();
    if (ectx.depth() == 0) ectx.push_frame("cas_ast");
    LocalVar* lv = ectx.lookup_local(name);
    if (!lv) {
        ectx.declare_local(name, width, is_signed, type_name ? type_name : "");
        lv = ectx.lookup_local(name);
    } else if (type_name && *type_name && lv->type_name.empty()) {
        lv->type_name = type_name;
    }
    if (lv) lv->value = LogicVal::make_known(width, val);
}

uint64_t StratifiedScheduler::cas_ast_get_local_u64(void* eng, const char* name, uint64_t fallback, bool* out_xz) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || !name) return fallback;
    auto& ectx = engine->evaluator.get_expr_eval().get_context();
    LocalVar* lv = ectx.lookup_local(name);
    if (lv) {
        if (lv->value.is_unknown()) {
            if (out_xz) *out_xz = true;
        }
        return lv->value.aval;
    }
    return fallback;
}

void StratifiedScheduler::cas_ast_exec_proc(void* eng, void* bp_ptr) {
    Engine* engine = static_cast<Engine*>(eng);
    BoundProcess* bp = static_cast<BoundProcess*>(bp_ptr);
    if (!engine || !bp || !bp->proc) return;
    auto& sched = engine->scheduler;
    const bool prev_in_exec = sched.in_cas_ast_exec_stmt;
    sched.in_cas_ast_exec_stmt = true;
    auto& ectx = engine->evaluator.get_expr_eval().get_context();
    ectx.push_frame(bp->scope + "::cas_ast_proc");
    for (const auto& s : bp->proc->body) {
        if (s) engine->evaluator.execute_statement(s.get(), *bp);
    }
    ectx.pop_frame();
    sched.in_cas_ast_exec_stmt = prev_in_exec;
}

void StratifiedScheduler::cas_ast_push_local_frame(void* eng) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine) return;
    engine->evaluator.get_expr_eval().get_context().push_frame("cas_ast_fb");
}

void StratifiedScheduler::cas_ast_pop_local_frame(void* eng) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine) return;
    auto& ectx = engine->evaluator.get_expr_eval().get_context();
    if (ectx.depth() > 0) ectx.pop_frame();
}

void StratifiedScheduler::cas_ast_copy_from_huge_slice(void* eng, uint32_t dst_id, uint32_t src_id, uint32_t src_lsb, uint32_t width) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || dst_id >= engine->netlist.size() || src_id >= engine->netlist.size() || width == 0) return;
    size_t dst_canon = engine->get_canonical_net_id(dst_id);
    size_t src_canon = engine->get_canonical_net_id(src_id);
    const LogicVal& sv = engine->netlist[src_canon].value;
    LogicVal& cur = engine->netlist[dst_canon].value;
    if (src_lsb >= sv.width) return;
    uint32_t eff_w = std::min(width, std::min(cur.width, sv.width - src_lsb));
    if (eff_w == 0) return;
    LogicVal lval = sv.extract_slice(src_lsb, eff_w);
    if (lval.width != cur.width || lval.is_signed != engine->netlist[dst_canon].is_signed) {
        lval = LogicOps::cast_width(lval, cur.width, engine->netlist[dst_canon].is_signed);
    }
    if (lval != cur) {
        auto& sched = engine->scheduler;
        engine->netlist[dst_id].set(lval);
        sync_net_to_native(dst_id, engine->netlist[dst_id], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        if (dst_canon != dst_id && dst_canon < engine->netlist.size()) {
            engine->netlist[dst_canon].set(lval);
            sync_net_to_native(dst_canon, engine->netlist[dst_canon], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
        }
        if (dst_canon < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[dst_canon]) {
                if (oid != dst_id && oid != dst_canon && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(lval);
                    sync_net_to_native(oid, engine->netlist[oid], sched.native_nets_u64, sched.native_nets_bval, sched.native_wide_aval, sched.native_wide_bval, sched.native_bval_mask, sched.native_wide_slot);
                }
            }
        }
        sched.notify_net_changed(dst_canon);
    }
}

void StratifiedScheduler::cas_ast_sync_fp_nets(void* eng, const uint64_t* nets, const uint32_t* nids, size_t count) {
    Engine* engine = static_cast<Engine*>(eng);
    if (!engine || !nets || !nids || count == 0) return;
    for (size_t i = 0; i < count; ++i) {
        uint32_t tid = nids[i];
        if (tid >= engine->netlist.size()) continue;
        uint32_t w = engine->netlist[tid].width;
        if (w == 0 || w > 64) continue;
        uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
        uint64_t nv = nets[tid] & mask;
        LogicVal lv(w, nv, 0ULL, engine->netlist[tid].is_signed);
        engine->netlist[tid].set(lv);
        size_t cid = (tid < engine->canonical_net_map.size()) ? engine->canonical_net_map[tid] : tid;
        if (cid != tid && cid < engine->netlist.size()) engine->netlist[cid].set(lv);
        if (cid < engine->alias_members.size()) {
            for (size_t oid : engine->alias_members[cid]) {
                if (oid != tid && oid != cid && oid < engine->netlist.size()) {
                    engine->netlist[oid].set(lv);
                }
            }
        }
    }
}

bool comb_dirty = true;
static bool topo_dirty = false;

void StratifiedScheduler::enqueue_rca(uint32_t rca_idx) {
    static const bool cas_no_topo = (std::getenv("CAS_NO_TOPO") != nullptr);
    bool has_topo = (current_sim_time > 0) && !cas_no_topo &&
                    ((llvm_dispatch.is_active && llvm_dispatch.topological_comb_fn != nullptr) ||
                     (native_dispatch.is_active && native_dispatch.topological_comb_fn != nullptr));
    if (has_topo) {
        if (rca_idx < is_topological_rca.size() && is_topological_rca[rca_idx]) {
            comb_dirty = true;
            topo_dirty = true;
            return;
        }
    }
    if (rca_enqueued.size() != engine.resolved_continuous_assigns.size()) {
        rca_enqueued.assign(engine.resolved_continuous_assigns.size(), 0);
    }
    if (rca_idx < rca_enqueued.size() && !rca_enqueued[rca_idx]) {
        rca_enqueued[rca_idx] = 1;
        dirty_rcas.push_back(rca_idx);
        comb_dirty = true;
    }
}

void StratifiedScheduler::enqueue_comb_proc(uint32_t proc_id) {
    if (comb_proc_enqueued.size() != engine.processes.size()) {
        comb_proc_enqueued.assign(engine.processes.size(), 0);
    }
    if (proc_id < comb_proc_enqueued.size() && !comb_proc_enqueued[proc_id]) {
        comb_proc_enqueued[proc_id] = 1;
        dirty_comb_procs.push_back(proc_id);
        comb_dirty = true;
    }
}

void StratifiedScheduler::enqueue_slice_binding(uint32_t slice_idx) {
    if (slice_binding_enqueued.size() != engine.slice_bindings.size()) {
        compute_comb_levels();
    slice_binding_enqueued.assign(engine.slice_bindings.size(), 0);
    }
    if (slice_idx < slice_binding_enqueued.size() && !slice_binding_enqueued[slice_idx]) {
        slice_binding_enqueued[slice_idx] = 1;
        dirty_slice_bindings.push_back(slice_idx);
        comb_dirty = true;
    }
}

void StratifiedScheduler::enqueue_mca(uint32_t mca_idx) {
    if (mca_enqueued.size() != engine.memory_continuous_assigns.size()) {
        mca_enqueued.assign(engine.memory_continuous_assigns.size(), 0);
    }
    if (mca_idx < mca_enqueued.size() && !mca_enqueued[mca_idx]) {
        mca_enqueued[mca_idx] = 1;
        dirty_mcas.push_back(mca_idx);
        comb_dirty = true;
    }
}

void StratifiedScheduler::compute_comb_levels() {
    const uint32_t num_rcas = static_cast<uint32_t>(engine.resolved_continuous_assigns.size());
    const uint32_t num_slices = static_cast<uint32_t>(engine.slice_bindings.size());
    const uint32_t num_procs = static_cast<uint32_t>(engine.processes.size());
    const uint32_t N = num_rcas + num_slices + num_procs;

    rca_comb_level.assign(num_rcas, 0);
    slice_comb_level.assign(num_slices, 0);
    proc_comb_level.assign(num_procs, 0);
    max_comb_level = 0;
    if (N == 0) return;

    std::vector<std::vector<uint32_t>> adj(N);
    std::vector<uint32_t> indeg(N, 0);

    auto collect_out_edges = [&](uint32_t u, size_t raw_nid) {
        if (raw_nid >= engine.netlist.size()) return;
        size_t canon = engine.get_canonical_net_id(raw_nid);
        if (canon < engine.fanout.net_to_rca.size()) {
            for (uint32_t r2 : engine.fanout.net_to_rca[canon]) {
                if (r2 != u) adj[u].push_back(r2);
            }
        }
        if (canon < net_to_slice_bindings.size()) {
            for (uint32_t s2 : net_to_slice_bindings[canon]) {
                uint32_t v = num_rcas + s2;
                if (v != u) adj[u].push_back(v);
            }
        }
        if (canon < engine.fanout.net_to_comb_proc.size()) {
            for (uint32_t p2 : engine.fanout.net_to_comb_proc[canon]) {
                uint32_t v = num_rcas + num_slices + p2;
                if (v != u) adj[u].push_back(v);
            }
        }
    };

    for (uint32_t r = 0; r < num_rcas; ++r) {
        collect_out_edges(r, engine.resolved_continuous_assigns[r].target.net_id);
    }
    for (uint32_t s = 0; s < num_slices; ++s) {
        collect_out_edges(num_rcas + s, engine.slice_bindings[s].dst.net_id);
    }
    for (uint32_t p = 0; p < num_procs; ++p) {
        const auto& bp = engine.processes[p];
        if (!bp.proc || !(bp.proc->type == ProcessType::COMBINATIONAL || bp.proc->is_always_comb || bp.proc->is_always_latch)) continue;
        uint32_t u = num_rcas + num_slices + p;
        for (uint32_t wnet : bp.comb_written_nets) {
            collect_out_edges(u, wnet);
        }
    }

    for (uint32_t u = 0; u < N; ++u) {
        if (adj[u].size() > 1) {
            std::sort(adj[u].begin(), adj[u].end());
            adj[u].erase(std::unique(adj[u].begin(), adj[u].end()), adj[u].end());
        }
        for (uint32_t v : adj[u]) {
            indeg[v]++;
        }
    }

    std::vector<uint32_t> level(N, 0);
    std::vector<uint32_t> q;
    q.reserve(N);
    for (uint32_t i = 0; i < N; ++i) {
        if (indeg[i] == 0) q.push_back(i);
    }

    uint32_t max_acyclic = 0;
    size_t head = 0;
    while (head < q.size()) {
        uint32_t u = q[head++];
        if (level[u] > max_acyclic) max_acyclic = level[u];
        for (uint32_t v : adj[u]) {
            if (level[u] + 1 > level[v]) level[v] = level[u] + 1;
            if (--indeg[v] == 0) q.push_back(v);
        }
    }

    bool has_cycle = (q.size() < N);
    uint32_t cycle_lvl = has_cycle ? (max_acyclic + 1) : max_acyclic;
    for (uint32_t i = 0; i < N; ++i) {
        uint32_t lvl = (indeg[i] > 0) ? cycle_lvl : level[i];
        if (i < num_rcas) rca_comb_level[i] = lvl;
        else if (i < num_rcas + num_slices) slice_comb_level[i - num_rcas] = lvl;
        else proc_comb_level[i - num_rcas - num_slices] = lvl;
    }
    max_comb_level = cycle_lvl;
}

void StratifiedScheduler::notify_net_changed(size_t net_id, const LogicVal* old_val) {
    if (net_id >= engine.netlist.size()) return;
    if (current_running_comb_proc != UINT32_MAX) {
        if (in_cas_ast_exec_stmt) {
            if (cas_exec_dirty_gen.size() != engine.netlist.size()) {
                cas_exec_dirty_gen.assign(engine.netlist.size(), 0);
            }
            if (cas_exec_dirty_gen[net_id] != cas_exec_gen) {
                cas_exec_dirty_gen[net_id] = cas_exec_gen;
                cas_exec_dirty_nets.push_back(net_id);
            }
        }
        if (comb_proc_saved_gen.size() != engine.netlist.size()) {
            comb_proc_saved_gen.assign(engine.netlist.size(), 0);
        }
        if (comb_proc_saved_gen[net_id] == comb_proc_save_gen) return;
        comb_proc_saved_gen[net_id] = comb_proc_save_gen;
        if (comb_proc_target_saves_len >= comb_proc_target_saves.size()) {
            comb_proc_target_saves.emplace_back();
        }
        auto& dst_entry = comb_proc_target_saves[comb_proc_target_saves_len++];
        dst_entry.net_id = net_id;
        if (old_val != nullptr && old_val->width > 0 && old_val->width <= 64 && !old_val->is_real && !old_val->is_string) {
            dst_entry.aval = old_val->aval;
            dst_entry.bval = old_val->bval;
            dst_entry.width = old_val->width;
        } else if (old_val != nullptr && old_val->width > 0) {
            dst_entry.width = 65U;
            dst_entry.wide_old = *old_val;
        } else {
            // width=0 sentinel so flush always notifies.
            dst_entry.width = 0;
        }
        return;
    }
    if (VpiRuntime::has_value_change_callbacks()) {
        VpiRuntime::dispatch_value_change(net_id, engine.netlist[net_id].value);
        size_t canon_nid = engine.get_canonical_net_id(net_id);
        if (canon_nid != net_id && canon_nid < engine.netlist.size()) {
            VpiRuntime::dispatch_value_change(canon_nid, engine.netlist[canon_nid].value);
        }
    }
    size_t canon_nid = engine.get_canonical_net_id(net_id);
    if (!skip_sync_in_flush && (native_dispatch.is_active || llvm_dispatch.is_active)) {
        sync_net_to_native(net_id, engine.netlist[net_id], native_nets_u64, native_nets_bval,
                           native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
        if (canon_nid != net_id && canon_nid < engine.netlist.size()) {
            sync_net_to_native(canon_nid, engine.netlist[canon_nid], native_nets_u64, native_nets_bval,
                               native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
        }
        if (canon_nid < engine.alias_members.size()) {
            for (size_t m_id : engine.alias_members[canon_nid]) {
                if (m_id < engine.netlist.size()) {
                    sync_net_to_native(m_id, engine.netlist[m_id], native_nets_u64, native_nets_bval,
                                       native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                }
            }
        }
    }
    if (canon_nid < engine.fanout.net_to_rca.size()) {
        const auto& rca_list = engine.fanout.net_to_rca[canon_nid];
        for (uint32_t rca_idx : rca_list) {
            enqueue_rca(rca_idx);
        }
    }
    if (canon_nid < engine.fanout.net_to_comb_proc.size()) {
        const auto& proc_list = engine.fanout.net_to_comb_proc[canon_nid];
        for (uint32_t proc_id : proc_list) {
            if (current_running_comb_proc != UINT32_MAX && proc_id == current_running_comb_proc) {
                continue;
            }
            enqueue_comb_proc(proc_id);
        }
    }
    if (canon_nid < net_to_slice_bindings.size()) {
        for (uint32_t s_idx : net_to_slice_bindings[canon_nid]) {
            enqueue_slice_binding(s_idx);
        }
    }
    if (net_id < net_to_slice_bindings.size() && net_id != canon_nid) {
        for (uint32_t s_idx : net_to_slice_bindings[net_id]) {
            enqueue_slice_binding(s_idx);
        }
    }
    if (canon_nid < engine.fanout.net_to_mca.size()) {
        for (uint32_t m_idx : engine.fanout.net_to_mca[canon_nid]) {
            enqueue_mca(m_idx);
        }
    }
    if (net_id < engine.fanout.net_to_mca.size() && net_id != canon_nid) {
        for (uint32_t m_idx : engine.fanout.net_to_mca[net_id]) {
            enqueue_mca(m_idx);
        }
    }
}

void StratifiedScheduler::flush_comb_proc_target_saves() {
    if (comb_proc_target_saves_len == 0) return;
    const size_t n = comb_proc_target_saves_len;
    comb_proc_target_saves_len = 0;
    comb_proc_target_saves_scratch.swap(comb_proc_target_saves);
    current_running_comb_proc = UINT32_MAX;
    ++comb_proc_save_gen;
    if (comb_proc_save_gen == 0) {
        std::fill(comb_proc_saved_gen.begin(), comb_proc_saved_gen.end(), 0);
        comb_proc_save_gen = 1;
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& entry = comb_proc_target_saves_scratch[i];
        size_t tid = entry.net_id;
        bool changed = (entry.width == 0);
        if (!changed) {
            const LogicVal& cur = engine.netlist[tid].value;
            changed = (entry.width <= 64 && !cur.is_real && !cur.is_string)
                ? (cur.width != entry.width || cur.aval != entry.aval || cur.bval != entry.bval)
                : (cur != entry.wide_old);
        }
        if (changed) {
            notify_net_changed(tid);
        }
    }
}

void StratifiedScheduler::notify_mem_changed(const std::string& mem_scoped_name) {
    comb_dirty = true;
    if (!mem_scoped_name.empty()) {
        auto it_r = engine.fanout.mem_to_rca.find(mem_scoped_name);
        if (it_r != engine.fanout.mem_to_rca.end()) {
            for (uint32_t rca_idx : it_r->second) {
                enqueue_rca(rca_idx);
            }
        }
        auto it_p = engine.fanout.mem_to_comb_proc.find(mem_scoped_name);
        if (it_p != engine.fanout.mem_to_comb_proc.end()) {
            for (uint32_t proc_id : it_p->second) {
                enqueue_comb_proc(proc_id);
            }
        }
        auto it_m = engine.fanout.mem_to_mca.find(mem_scoped_name);
        if (it_m != engine.fanout.mem_to_mca.end()) {
            for (uint32_t mca_idx : it_m->second) {
                enqueue_mca(mca_idx);
            }
        }
        return;
    }
    for (uint32_t rca_idx : engine.fanout.mem_reading_rcas) {
        enqueue_rca(rca_idx);
    }
    for (uint32_t proc_id : engine.fanout.mem_reading_comb_procs) {
        enqueue_comb_proc(proc_id);
    }
    for (uint32_t mca_idx : engine.fanout.mem_reading_mcas) {
        enqueue_mca(mca_idx);
    }
}

bool StratifiedScheduler::collect_topo_xz_dirty_rcas(bool topo_ran) {
    ++xz_gen;
    if (xz_gen == 0) {
        std::fill(xz_target_gen.begin(), xz_target_gen.end(), 0);
        xz_gen = 1;
    }
    if (xz_target_gen.size() != engine.netlist.size()) {
        xz_target_gen.assign(engine.netlist.size(), 0);
    }
    if (rca_enqueued.size() != engine.resolved_continuous_assigns.size()) {
        rca_enqueued.assign(engine.resolved_continuous_assigns.size(), 0);
    }
    if (!topo_rca_all_srcs_built) {
        topo_src_to_rcas.assign(engine.netlist.size(), {});
        for (uint32_t ridx : topo_rca_list) {
            const auto& r = engine.resolved_continuous_assigns[ridx];
            if (r.compiled_expr.is_compiled) {
                for (const auto& inst : r.compiled_expr.instructions) {
                    if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                        if (inst.arg0 < topo_src_to_rcas.size()) topo_src_to_rcas[inst.arg0].push_back(ridx);
                    }
                }
            } else {
                auto it_ast = native_dispatch.topo_ast_rca_srcs.find(ridx);
                if (it_ast != native_dispatch.topo_ast_rca_srcs.end()) {
                    if (r.target.net_id < topo_src_to_rcas.size()) topo_src_to_rcas[r.target.net_id].push_back(ridx);
                    for (uint32_t s : it_ast->second) {
                        if (s < topo_src_to_rcas.size()) topo_src_to_rcas[s].push_back(ridx);
                    }
                }
            }
        }
        for (auto& vec : topo_src_to_rcas) {
            if (vec.size() > 1) {
                std::sort(vec.begin(), vec.end());
                vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
            }
        }
        topo_rca_all_srcs_built = true;
    }
    if (xz_src_last_cc.size() != engine.netlist.size()) {
        xz_src_last_cc.assign(engine.netlist.size(), UINT64_MAX);
    }
    bool topo_has_xz = false;
    for (uint32_t sid : topo_src_nets) {
        bool sid_xz = (sid < native_bval_mask.size() && native_bval_mask[sid] != 0);
        if (!sid_xz && sid < engine.netlist.size() && engine.netlist[sid].width > 64 && engine.netlist[sid].width <= 2048 &&
            sid < native_wide_slot.size() && native_wide_slot[sid] != UINT32_MAX) {
            size_t base = static_cast<size_t>(native_wide_slot[sid]) * 32ULL;
            size_t nw = (engine.netlist[sid].width + 63U) >> 6U;
            for (size_t k = 0; k < nw && base + k < native_wide_bval.size(); ++k) {
                if (native_wide_bval[base + k] != 0ULL) { sid_xz = true; break; }
            }
        }
        if (sid_xz) {
            topo_has_xz = true;
            uint64_t cc = (sid < engine.netlist.size()) ? engine.netlist[sid].change_counter : 0ULL;
            bool need_enq = topo_ran || (sid < xz_src_last_cc.size() && xz_src_last_cc[sid] != cc);
            if (sid < xz_src_last_cc.size()) xz_src_last_cc[sid] = cc;
            if (sid < topo_src_to_rcas.size()) {
                for (uint32_t rca_idx : topo_src_to_rcas[sid]) {
                    const auto& rca = engine.resolved_continuous_assigns[rca_idx];
                    if (rca.target.net_id < xz_target_gen.size()) xz_target_gen[rca.target.net_id] = xz_gen;
                    if (need_enq && rca_idx < rca_enqueued.size() && !rca_enqueued[rca_idx]) {
                        rca_enqueued[rca_idx] = 1;
                        dirty_rcas.push_back(rca_idx);
                    }
                }
            }
        }
    }
    return topo_has_xz;
}

void StratifiedScheduler::propagate_comb() {
    if (!comb_dirty && dirty_rcas.empty() && dirty_comb_procs.empty() && dirty_slice_bindings.empty() && dirty_mcas.empty() && engine.procedural_assign_active_nets.empty()) return;
    if (current_sim_time > 0 && native_dispatch.is_active && native_dispatch.set_ast_runtime_fn && !native_dispatch.ast_runtime.nets_u64) {
        bind_ast_runtime();
    }
    auto& prof = CasNativeProfile::instance();
    auto t_pc_start = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    delta_cycles_count++;
    size_t iters = 0;
    bool changed = true;
    const size_t max_delta_cycles = 100;

    while (changed && iters < max_delta_cycles) {
        changed = false;
        iters++;

        // 0. Monolithic Topological RCA / Zero-Queue Dirty-Bitmask Combinational Fixed-Point Fast Path
        bool fixpoint_ran_ok = false;
        static const bool cas_no_topo = (std::getenv("CAS_NO_TOPO") != nullptr);
        static const bool cas_no_fixpoint = (std::getenv("CAS_NO_FIXPOINT") != nullptr);
        bool run_fixpoint = (iters == 1 || topo_dirty);
        if (!run_fixpoint && !dirty_comb_procs.empty()) {
            for (uint32_t pid : dirty_comb_procs) {
                if (pid < is_fixpoint_proc.size() && is_fixpoint_proc[pid]) {
                    run_fixpoint = true;
                    break;
                }
            }
        }
        if (current_sim_time > 0 && run_fixpoint && native_dispatch.is_active &&
            native_dispatch.comb_fixpoint_fn != nullptr && !llvm_dispatch.is_active &&
            !cas_no_topo && !cas_no_fixpoint) {
            auto t0 = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            std::fill(fixpoint_dirty_proc_mask.begin(), fixpoint_dirty_proc_mask.end(), 0ULL);
            for (uint32_t pid : dirty_comb_procs) {
                if (pid < fixpoint_proc_to_idx.size()) {
                    uint32_t fp_idx = fixpoint_proc_to_idx[pid];
                    if (fp_idx != UINT32_MAX) {
                        fixpoint_dirty_proc_mask[fp_idx >> 6U] |= (1ULL << (fp_idx & 63U));
                    }
                }
            }
            const uint8_t run_topo = (topo_dirty || !topo_ran_once) ? 1 : 0;
            topo_ran_once = true;
            uint32_t fp_mod_cnt = 0;
            if (native_dispatch.comb_fixpoint_fn(
                    native_nets_u64.data(),
                    native_bval_mask.data(),
                    fixpoint_modified_flags.data(),
                    fixpoint_prev_nets.data(),
                    fixpoint_dirty_proc_mask.data(),
                    fixpoint_deferred_proc_mask.data(),
                    run_topo,
                    fixpoint_mod_list.data(),
                    &fp_mod_cnt)) {
                fixpoint_ran_ok = true;
                topo_dirty = false;

                if (!dirty_comb_procs.empty()) {
                    size_t w = 0;
                    for (size_t i = 0; i < dirty_comb_procs.size(); ++i) {
                        uint32_t pid = dirty_comb_procs[i];
                        if (pid < is_fixpoint_proc.size() && is_fixpoint_proc[pid]) {
                            if (pid < comb_proc_enqueued.size()) comb_proc_enqueued[pid] = 0;
                        } else {
                            dirty_comb_procs[w++] = pid;
                        }
                    }
                    dirty_comb_procs.resize(w);
                }

                for (size_t w = 0; w < fixpoint_deferred_proc_mask.size(); ++w) {
                    uint64_t m = fixpoint_deferred_proc_mask[w];
                    while (m) {
                        unsigned bit = (unsigned)__builtin_ctzll(m);
                        m &= (m - 1ULL);
                        size_t fp_idx = (w << 6U) + bit;
                        if (fp_idx < native_dispatch.fixpoint_proc_ids.size()) {
                            enqueue_comb_proc(native_dispatch.fixpoint_proc_ids[fp_idx]);
                        }
                    }
                }

                bool topo_has_xz = collect_topo_xz_dirty_rcas(run_topo != 0);

                for (uint32_t mi = 0; mi < fp_mod_cnt; ++mi) {
                    uint32_t mid = fixpoint_mod_list[mi];
                    fixpoint_modified_flags[mid] = 0;
                    uint32_t ridx = (mid < fixpoint_target_rec_idx.size()) ? fixpoint_target_rec_idx[mid] : UINT32_MAX;
                    if (ridx == UINT32_MAX) continue;
                    const auto& rec = fixpoint_target_records[ridx];
                    if (rec.width > 64) continue;
                    if (engine.netlist[rec.net_id].has_procedural_assign) continue;
                    if (topo_has_xz && rec.net_id < xz_target_gen.size() && xz_target_gen[rec.net_id] == xz_gen) continue;
                    uint64_t val = native_nets_u64[rec.net_id];
                    if (val != engine.netlist[rec.net_id].value.aval || engine.netlist[rec.net_id].value.bval != 0) {
                        uint64_t mask = (rec.width >= 64) ? ~0ULL : ((1ULL << rec.width) - 1ULL);
                        uint64_t masked = val & mask;
                        auto set_fp_net = [&](size_t id) {
                            auto& n = engine.netlist[id];
                            if (n.value.width == rec.width && n.value.is_signed == rec.is_signed && n.value.wide_aval.empty() && n.value.wide_bval.empty()) {
                                n.prev_value.aval = n.value.aval;
                                n.prev_value.bval = n.value.bval;
                                n.prev_value.width = n.value.width;
                                n.value.aval = masked;
                                n.value.bval = 0ULL;
                                n.modified = true;
                                n.change_counter++;
                                Net::global_net_change_count++;
                                n.changed_in_current_sim_time = true;
                            } else {
                                n.set(LogicVal::from_u64_2state(masked, rec.width, rec.is_signed));
                            }
                            native_nets_u64[id] = masked;
                            if (id < native_bval_mask.size()) native_bval_mask[id] = 0;
                        };
                        set_fp_net(rec.net_id);
                        if (rec.canon_id != rec.net_id && rec.canon_id < engine.netlist.size()) set_fp_net(rec.canon_id);
                        if (rec.canon_id < engine.alias_members.size()) {
                            for (size_t other_id : engine.alias_members[rec.canon_id]) {
                                if (other_id != rec.net_id && other_id < engine.netlist.size()) set_fp_net(other_id);
                            }
                        }
                        notify_net_changed(rec.canon_id);
                    }
                }
                if (!topo_has_xz) topo_dirty = false;
                if (prof.enabled) {
                    prof.comb_topo_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                }
            }
        }

        auto topo_fn = (!fixpoint_ran_ok && current_sim_time > 0 && !cas_no_topo)
                       ? ((llvm_dispatch.is_active && llvm_dispatch.topological_comb_fn != nullptr)
                          ? llvm_dispatch.topological_comb_fn
                          : (native_dispatch.is_active ? native_dispatch.topological_comb_fn : nullptr))
                       : nullptr;
        if (topo_fn != nullptr && (iters == 1 || topo_dirty)) {
            auto t0 = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            topo_dirty = false;
            topo_fn(native_nets_u64.data());

            bool topo_has_xz = collect_topo_xz_dirty_rcas(true);

            for (const auto& rec : topological_target_records) {
                if (engine.netlist[rec.net_id].has_procedural_assign) continue;
                if (topo_has_xz && rec.net_id < xz_target_gen.size() && xz_target_gen[rec.net_id] == xz_gen) continue;
                uint64_t val = native_nets_u64[rec.net_id];
                if (val != engine.netlist[rec.net_id].value.aval || engine.netlist[rec.net_id].value.bval != 0) {
                    LogicVal lval = LogicVal::from_u64_2state(val, rec.width, rec.is_signed);
                    engine.netlist[rec.net_id].set(lval);
                    if (rec.net_id < native_bval_mask.size()) native_bval_mask[rec.net_id] = 0;
                    if (rec.canon_id != rec.net_id && rec.canon_id < engine.netlist.size()) {
                        engine.netlist[rec.canon_id].set(lval);
                        native_nets_u64[rec.canon_id] = val;
                        if (rec.canon_id < native_bval_mask.size()) native_bval_mask[rec.canon_id] = 0;
                    }
                    if (rec.canon_id < engine.alias_members.size()) {
                        for (size_t other_id : engine.alias_members[rec.canon_id]) {
                            if (other_id != rec.net_id && other_id < engine.netlist.size()) {
                                engine.netlist[other_id].set(lval);
                                native_nets_u64[other_id] = val;
                                if (other_id < native_bval_mask.size()) native_bval_mask[other_id] = 0;
                            }
                        }
                    }
                    notify_net_changed(rec.canon_id);
                }
            }
            if (prof.enabled) {
                prof.comb_topo_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            }
        }

        if (memory_fastpath.bus.is_valid && iters == 1) {
            if (memory_fastpath.post_comb_sync(engine, native_nets_u64.data(), this)) {
                changed = true;
            }
        }

        if (!dirty_slice_bindings.empty()) {
            auto t0 = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            current_slice_batch_scratch.clear();
            current_slice_batch_scratch.swap(dirty_slice_bindings);
            for (uint32_t s_idx : current_slice_batch_scratch) {
                if (s_idx < slice_binding_enqueued.size()) slice_binding_enqueued[s_idx] = 0;
            }
            if (slice_bind_meta.size() != engine.slice_bindings.size()) {
                slice_bind_meta.resize(engine.slice_bindings.size());
                for (size_t bi = 0; bi < engine.slice_bindings.size(); ++bi) {
                    const auto& b = engine.slice_bindings[bi];
                    SliceBindMeta m;
                    m.src_cid = (b.src.net_id < engine.canonical_net_map.size()) ? static_cast<uint32_t>(engine.canonical_net_map[b.src.net_id]) : static_cast<uint32_t>(b.src.net_id);
                    m.dst_cid = (b.dst.net_id < engine.canonical_net_map.size()) ? static_cast<uint32_t>(engine.canonical_net_map[b.dst.net_id]) : static_cast<uint32_t>(b.dst.net_id);
                    const auto& sn = engine.netlist[m.src_cid];
                    const auto& dn_raw = engine.netlist[b.dst.net_id];
                    const auto& dn = engine.netlist[m.dst_cid];
                    if (dn_raw.has_procedural_assign) m.flags |= 8U;
                    if (dn.type_name == "bit" || dn.type_name == "int" || dn.type_name == "byte" ||
                        dn.type_name == "shortint" || dn.type_name == "longint") m.flags |= 1U;
                    if (sn.value.is_real || dn.value.is_real || sn.value.is_string || dn.value.is_string ||
                        dn.type_name == "real" || dn.type_name == "shortreal" || dn.type_name == "string" ||
                        dn_raw.type_name == "real" || dn_raw.type_name == "shortreal" || dn_raw.type_name == "string") m.flags |= 2U;
                    if (dn.kind != NetKind::VAR &&
                        ((b.dst.net_id < net_has_rca_driver.size() && net_has_rca_driver[b.dst.net_id]) ||
                         (b.dst.net_id < net_slice_drive_count.size() && net_slice_drive_count[b.dst.net_id] > 1))) m.flags |= 4U;
                    slice_bind_meta[bi] = m;
                }
            }
            for (uint32_t s_idx : current_slice_batch_scratch) {
                if (s_idx >= engine.slice_bindings.size()) continue;
                auto& bind = engine.slice_bindings[s_idx];
                const auto& meta = slice_bind_meta[s_idx];
                if (meta.flags & 8U) continue;
                if (bind.src.width > 64 && bind.src.width == bind.dst.width &&
                    (bind.src.offset & 63U) == 0 && (bind.dst.offset & 63U) == 0) {
                    size_t src_cid = meta.src_cid;
                    size_t dst_cid = meta.dst_cid;
                    auto& snet = engine.netlist[src_cid];
                    auto& dnet = engine.netlist[dst_cid];
                    if (snet.width > 64 && dnet.width > 64 && !(meta.flags & 2U)) {
                        bool has_mult = (meta.flags & 4U) != 0;
                        uint32_t swi = bind.src.offset >> 6U;
                        uint32_t dwi = bind.dst.offset >> 6U;
                        size_t nw = (bind.dst.width + 63U) >> 6U;
                        uint32_t rem = bind.dst.width & 63U;
                        uint64_t last_mask = (rem == 0) ? ~0ULL : ((1ULL << rem) - 1ULL);
                        if (!has_mult &&
                            swi + nw <= snet.value.wide_aval.size() && swi + nw <= snet.value.wide_bval.size() &&
                            dwi + nw <= dnet.value.wide_aval.size() && dwi + nw <= dnet.value.wide_bval.size()) {
                            bool coerce_2s = (meta.flags & 1U) != 0;
                            bool same = true;
                            for (size_t k = 0; k < nw; ++k) {
                                uint64_t m = (k + 1 == nw) ? last_mask : ~0ULL;
                                uint64_t sa = snet.value.wide_aval[swi + k] & m;
                                uint64_t sb = snet.value.wide_bval[swi + k] & m;
                                if (coerce_2s) { sa &= ~sb; sb = 0ULL; }
                                if ((dnet.value.wide_aval[dwi + k] & m) != sa || (dnet.value.wide_bval[dwi + k] & m) != sb) {
                                    same = false;
                                    break;
                                }
                            }
                            if (same) continue;
                            for (size_t k = 0; k < nw; ++k) {
                                uint64_t m = (k + 1 == nw) ? last_mask : ~0ULL;
                                uint64_t sa = snet.value.wide_aval[swi + k] & m;
                                uint64_t sb = snet.value.wide_bval[swi + k] & m;
                                if (coerce_2s) { sa &= ~sb; sb = 0ULL; }
                                dnet.value.wide_aval[dwi + k] = (dnet.value.wide_aval[dwi + k] & ~m) | sa;
                                dnet.value.wide_bval[dwi + k] = (dnet.value.wide_bval[dwi + k] & ~m) | sb;
                            }
                            if (dwi == 0) {
                                dnet.value.aval = dnet.value.wide_aval[0];
                                dnet.value.bval = dnet.value.wide_bval[0];
                            }
                            sync_wide_words_inplace(&engine, *this, dst_cid, bind.dst.net_id, dwi, nw, dnet.value);
                            skip_sync_in_flush = true;
                            notify_net_changed(bind.dst.net_id);
                            skip_sync_in_flush = false;
                            changed = true;
                            continue;
                        }
                    }
                }
                if (bind.src.width > 64 && bind.src.width == bind.dst.width && bind.dst.width <= 2048) {
                    size_t src_cid = meta.src_cid;
                    size_t dst_cid = meta.dst_cid;
                    auto& snet = engine.netlist[src_cid];
                    auto& dnet = engine.netlist[dst_cid];
                    if (snet.width > 64 && dnet.width > 64 && !(meta.flags & 2U)) {
                        bool has_mult = (meta.flags & 4U) != 0;
                        uint32_t eff_w = bind.dst.width;
                        uint32_t nw = (eff_w + 63U) >> 6U;
                        uint32_t sbo = bind.src.offset & 63U;
                        uint32_t swi = bind.src.offset >> 6U;
                        uint32_t dbo = bind.dst.offset & 63U;
                        uint32_t dwi = bind.dst.offset >> 6U;
                        uint32_t snw = (sbo + eff_w + 63U) >> 6U;
                        uint32_t dnw = (dbo + eff_w + 63U) >> 6U;
                        if (!has_mult && nw <= 32U &&
                            swi + snw <= snet.value.wide_aval.size() && swi + snw <= snet.value.wide_bval.size() &&
                            dwi + dnw <= dnet.value.wide_aval.size() && dwi + dnw <= dnet.value.wide_bval.size()) {
                            bool coerce_2s = (meta.flags & 1U) != 0;
                            uint32_t rem = eff_w & 63U;
                            uint64_t last_mask = (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);
                            uint64_t sa_w[32], sb_w[32];
                            bool same = true;
                            for (uint32_t k = 0; k < nw; ++k) {
                                uint64_t m = (k + 1U == nw) ? last_mask : ~0ULL;
                                uint64_t sa = snet.value.wide_aval[swi + k] >> sbo;
                                uint64_t sb = snet.value.wide_bval[swi + k] >> sbo;
                                if (sbo != 0U && swi + k + 1U < snet.value.wide_aval.size()) {
                                    sa |= (snet.value.wide_aval[swi + k + 1U] << (64U - sbo));
                                    sb |= (snet.value.wide_bval[swi + k + 1U] << (64U - sbo));
                                }
                                sa &= m; sb &= m;
                                if (coerce_2s) { sa &= ~sb; sb = 0ULL; }
                                sa_w[k] = sa; sb_w[k] = sb;
                                uint64_t da = dnet.value.wide_aval[dwi + k] >> dbo;
                                uint64_t db = dnet.value.wide_bval[dwi + k] >> dbo;
                                if (dbo != 0U && dwi + k + 1U < dnet.value.wide_aval.size()) {
                                    da |= (dnet.value.wide_aval[dwi + k + 1U] << (64U - dbo));
                                    db |= (dnet.value.wide_bval[dwi + k + 1U] << (64U - dbo));
                                }
                                if ((da & m) != sa || (db & m) != sb) same = false;
                            }
                            if (same) continue;
                            for (uint32_t k = 0; k < nw; ++k) {
                                uint64_t m = (k + 1U == nw) ? last_mask : ~0ULL;
                                uint64_t lo_m = m << dbo;
                                dnet.value.wide_aval[dwi + k] = (dnet.value.wide_aval[dwi + k] & ~lo_m) | (sa_w[k] << dbo);
                                dnet.value.wide_bval[dwi + k] = (dnet.value.wide_bval[dwi + k] & ~lo_m) | (sb_w[k] << dbo);
                                if (dbo != 0U) {
                                    uint64_t hi_m = m >> (64U - dbo);
                                    if (hi_m != 0ULL && dwi + k + 1U < dnet.value.wide_aval.size()) {
                                        dnet.value.wide_aval[dwi + k + 1U] = (dnet.value.wide_aval[dwi + k + 1U] & ~hi_m) | (sa_w[k] >> (64U - dbo));
                                        dnet.value.wide_bval[dwi + k + 1U] = (dnet.value.wide_bval[dwi + k + 1U] & ~hi_m) | (sb_w[k] >> (64U - dbo));
                                    }
                                }
                            }
                            if (dwi == 0U) {
                                dnet.value.aval = dnet.value.wide_aval[0];
                                dnet.value.bval = dnet.value.wide_bval[0];
                            }
                            sync_wide_words_inplace(&engine, *this, dst_cid, bind.dst.net_id, dwi, dnw, dnet.value);
                            skip_sync_in_flush = true;
                            notify_net_changed(bind.dst.net_id);
                            skip_sync_in_flush = false;
                            changed = true;
                            continue;
                        }
                    }
                }
                if (bind.src.width > 0 && bind.src.width <= 64 && bind.dst.width > 0 && bind.dst.width <= 64) {
                    size_t src_cid = meta.src_cid;
                    size_t dst_cid = meta.dst_cid;
                    auto& snet = engine.netlist[src_cid];
                    auto& dnet = engine.netlist[dst_cid];
                    if (!(meta.flags & 2U) &&
                        (bind.src.width >= bind.dst.width || !snet.is_signed) &&
                        ((dnet.width <= 64 && bind.dst.offset + bind.dst.width <= 64) ||
                         (dnet.width > 64 && (bind.dst.offset & 63U) + bind.dst.width <= 64))) {
                        bool has_mult = (meta.flags & 4U) != 0;
                        if (!has_mult) {
                            uint64_t smask = (bind.src.width >= 64) ? ~0ULL : ((1ULL << bind.src.width) - 1ULL);
                            uint64_t mask = (bind.dst.width >= 64) ? ~0ULL : ((1ULL << bind.dst.width) - 1ULL);
                            uint64_t sa = 0ULL, sb = 0ULL;
                            bool src_ok = false;
                            if (snet.width <= 64) {
                                if (bind.src.offset + bind.src.width <= 64) {
                                    sa = (snet.value.aval >> bind.src.offset) & smask;
                                    sb = (snet.value.bval >> bind.src.offset) & smask;
                                    src_ok = true;
                                }
                            } else {
                                uint32_t wi = bind.src.offset >> 6U, bo = bind.src.offset & 63U;
                                if (wi < snet.value.wide_aval.size() && wi < snet.value.wide_bval.size()) {
                                    sa = snet.value.wide_aval[wi] >> bo;
                                    sb = snet.value.wide_bval[wi] >> bo;
                                    if (bo + bind.src.width > 64U) {
                                        if (wi + 1U < snet.value.wide_aval.size() && wi + 1U < snet.value.wide_bval.size()) {
                                            sa |= (snet.value.wide_aval[wi + 1U] << (64U - bo));
                                            sb |= (snet.value.wide_bval[wi + 1U] << (64U - bo));
                                            src_ok = true;
                                        }
                                    } else {
                                        src_ok = true;
                                    }
                                    sa &= smask;
                                    sb &= smask;
                                }
                            }
                            if (src_ok) {
                            sa &= mask;
                            sb &= mask;
                            if (dnet.type_name == "bit" || dnet.type_name == "int" || dnet.type_name == "byte" || dnet.type_name == "shortint" || dnet.type_name == "longint") {
                                sa &= ~sb;
                                sb = 0ULL;
                            }
                            if (dnet.width > 64) {
                                uint32_t dwi = bind.dst.offset >> 6U, dbo = bind.dst.offset & 63U;
                                if (dwi < dnet.value.wide_aval.size() && dwi < dnet.value.wide_bval.size()) {
                                    uint64_t da = (dnet.value.wide_aval[dwi] >> dbo) & mask;
                                    uint64_t db = (dnet.value.wide_bval[dwi] >> dbo) & mask;
                                    if (sa == da && sb == db) continue;
                                    uint64_t dmask_shifted = mask << dbo;
                                    dnet.value.wide_aval[dwi] = (dnet.value.wide_aval[dwi] & ~dmask_shifted) | (sa << dbo);
                                    dnet.value.wide_bval[dwi] = (dnet.value.wide_bval[dwi] & ~dmask_shifted) | (sb << dbo);
                                    if (dwi == 0) {
                                        dnet.value.aval = dnet.value.wide_aval[0];
                                        dnet.value.bval = dnet.value.wide_bval[0];
                                    }
                                    sync_wide_words_inplace(&engine, *this, dst_cid, bind.dst.net_id, dwi, 1, dnet.value);
                                    notify_net_changed(bind.dst.net_id);
                                    changed = true;
                                    continue;
                                }
                            } else {
                            uint64_t da = (dnet.value.aval >> bind.dst.offset) & mask;
                            uint64_t db = (dnet.value.bval >> bind.dst.offset) & mask;
                            if (sa == da && sb == db) continue;
                            uint64_t dmask_shifted = mask << bind.dst.offset;
                            uint64_t na = (dnet.value.aval & ~dmask_shifted) | (sa << bind.dst.offset);
                            uint64_t nb = (dnet.value.bval & ~dmask_shifted) | (sb << bind.dst.offset);
                            dnet.set_scalar_fast(na, nb);
                            sync_net_to_native(dst_cid, dnet, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                            if (bind.dst.net_id != dst_cid) {
                                auto& dn2 = engine.netlist[bind.dst.net_id];
                                dn2.set_scalar_fast(na, nb);
                                sync_net_to_native(bind.dst.net_id, dn2, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                            }
                            if (dst_cid < engine.alias_members.size()) {
                                for (size_t oid : engine.alias_members[dst_cid]) {
                                    if (oid != dst_cid && oid != bind.dst.net_id && oid < engine.netlist.size()) {
                                        auto& dno = engine.netlist[oid];
                                        dno.set_scalar_fast(na, nb);
                                        sync_net_to_native(oid, dno, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                    }
                                }
                            }
                            skip_sync_in_flush = true;
                            notify_net_changed(bind.dst.net_id);
                            skip_sync_in_flush = false;
                            changed = true;
                            continue;
                            }
                            }
                        }
                    }
                }
                if (bind.src.width > 0 && bind.src.width <= 64 && bind.dst.width > 0 && bind.dst.width <= 64 &&
                    bind.src.net_id < engine.netlist.size() && bind.dst.net_id < engine.netlist.size()) {
                    size_t src_cid = (bind.src.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[bind.src.net_id] : bind.src.net_id;
                    size_t dst_cid = (bind.dst.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[bind.dst.net_id] : bind.dst.net_id;
                    const auto& snet = engine.netlist[src_cid];
                    auto& dnet = engine.netlist[dst_cid];
                    if (!snet.value.is_real && !snet.value.is_string && !dnet.value.is_real && !dnet.value.is_string &&
                        snet.width > 0 && dnet.width > 0 && bind.src.offset < snet.width && bind.dst.offset < dnet.width) {
                        auto read_u64_slice = [](const Net& n, uint32_t off, uint32_t w, uint64_t& oa, uint64_t& ob) {
                            uint64_t m = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
                            if (n.width <= 64) {
                                oa = (n.value.aval >> off) & m;
                                ob = (n.value.bval >> off) & m;
                            } else {
                                uint32_t wi = off >> 6U, bo = off & 63U;
                                uint64_t a = (wi < n.value.wide_aval.size()) ? (n.value.wide_aval[wi] >> bo) : 0ULL;
                                uint64_t b = (wi < n.value.wide_bval.size()) ? (n.value.wide_bval[wi] >> bo) : 0ULL;
                                if (bo + w > 64U) {
                                    uint32_t sh = 64U - bo;
                                    if (wi + 1U < n.value.wide_aval.size()) a |= (n.value.wide_aval[wi + 1U] << sh);
                                    if (wi + 1U < n.value.wide_bval.size()) b |= (n.value.wide_bval[wi + 1U] << sh);
                                }
                                oa = a & m; ob = b & m;
                            }
                        };
                        uint64_t sa = 0, sb = 0, da = 0, db = 0;
                        uint32_t eff_sw = std::min(bind.src.width, snet.width - bind.src.offset);
                        uint32_t eff_dw = std::min(bind.dst.width, dnet.width - bind.dst.offset);
                        read_u64_slice(snet, bind.src.offset, eff_sw, sa, sb);
                        if (bind.dst.width > eff_sw && snet.is_signed && eff_sw > 0 && eff_sw < 64) {
                            uint64_t sb_top = (sb >> (eff_sw - 1)) & 1ULL;
                            uint64_t sa_top = (sa >> (eff_sw - 1)) & 1ULL;
                            uint64_t ext_m = ~((1ULL << eff_sw) - 1ULL);
                            if (sb_top) {
                                sb |= ext_m;
                                if (sa_top) sa |= ext_m;
                            } else if (sa_top) {
                                sa |= ext_m;
                            }
                        }
                        uint64_t dm = (eff_dw >= 64) ? ~0ULL : ((1ULL << eff_dw) - 1ULL);
                        sa &= dm; sb &= dm;
                        const auto& dn_raw = engine.netlist[bind.dst.net_id];
                        if (dn_raw.type_name == "bit" || dn_raw.type_name == "int" || dn_raw.type_name == "byte" ||
                            dn_raw.type_name == "shortint" || dn_raw.type_name == "longint") {
                            sa &= ~sb; sb = 0ULL;
                        }
                        read_u64_slice(dnet, bind.dst.offset, eff_dw, da, db);
                        if (dn_raw.kind != NetKind::VAR) {
                            bool has_multiple_drivers = (bind.dst.net_id < net_has_rca_driver.size() && net_has_rca_driver[bind.dst.net_id]) ||
                                                        (bind.dst.net_id < net_slice_drive_count.size() && net_slice_drive_count[bind.dst.net_id] > 1);
                            if (has_multiple_drivers) {
                                uint64_t src_is_z = (~sa) & sb & dm;
                                uint64_t dst_is_known = (~db) & dm;
                                uint64_t preserve = src_is_z & dst_is_known;
                                if (preserve) {
                                    sa = (sa & ~preserve) | (da & preserve);
                                    sb = (sb & ~preserve) | (db & preserve);
                                }
                            }
                        }
                        if (sa == da && sb == db) continue;
                        if (dnet.width > 64) {
                            cas_ast_write_huge_slice_4s(&engine, static_cast<uint32_t>(bind.dst.net_id),
                                                        bind.dst.offset, eff_dw, &sa, &sb);
                            sync_net_to_native(dst_cid, dnet, native_nets_u64, native_nets_bval,
                                               native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                            changed = true;
                            continue;
                        } else if (!dn_raw.has_procedural_assign && !dnet.has_procedural_assign && !dnet.value.is_real && !dnet.value.is_string) {
                            uint64_t dmask_shifted = dm << bind.dst.offset;
                            uint64_t na = (dnet.value.aval & ~dmask_shifted) | (sa << bind.dst.offset);
                            uint64_t nb = (dnet.value.bval & ~dmask_shifted) | (sb << bind.dst.offset);
                            dnet.set_scalar_fast(na, nb);
                            sync_net_to_native(dst_cid, dnet, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                            if (bind.dst.net_id != dst_cid) {
                                auto& dn2 = engine.netlist[bind.dst.net_id];
                                dn2.set_scalar_fast(na, nb);
                                sync_net_to_native(bind.dst.net_id, dn2, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                            }
                            if (dst_cid < engine.alias_members.size()) {
                                for (size_t oid : engine.alias_members[dst_cid]) {
                                    if (oid != dst_cid && oid != bind.dst.net_id && oid < engine.netlist.size()) {
                                        auto& dno = engine.netlist[oid];
                                        dno.set_scalar_fast(na, nb);
                                        sync_net_to_native(oid, dno, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                    }
                                }
                            }
                            skip_sync_in_flush = true;
                            notify_net_changed(bind.dst.net_id);
                            skip_sync_in_flush = false;
                            changed = true;
                            continue;
                        }
                    }
                }
                LogicVal src_val = engine.evaluator.read_slice(bind.src);
                bool dst_is_real = (engine.netlist[bind.dst.net_id].type_name == "real" || engine.netlist[bind.dst.net_id].type_name == "shortreal" || engine.netlist[bind.dst.net_id].value.is_real);
                if (dst_is_real) {
                    src_val = LogicVal::make_real(src_val.to_real());
                } else if (src_val.is_real) {
                    src_val = LogicOps::cast_width(src_val, bind.dst.width, engine.netlist[bind.dst.net_id].is_signed);
                } else if (src_val.width != bind.dst.width && !src_val.is_string) {
                    src_val = LogicOps::cast_width(src_val, bind.dst.width, engine.netlist[bind.dst.net_id].is_signed);
                }
                if (engine.netlist[bind.dst.net_id].type_name == "bit" || engine.netlist[bind.dst.net_id].type_name == "int" || engine.netlist[bind.dst.net_id].type_name == "byte" || engine.netlist[bind.dst.net_id].type_name == "shortint" || engine.netlist[bind.dst.net_id].type_name == "longint") {
                    src_val.coerce_to_2state();
                }
                LogicVal dst_val = engine.evaluator.read_slice(bind.dst);
                LogicVal val_to_write = src_val;
                if (engine.netlist[bind.dst.net_id].kind != NetKind::VAR && !engine.netlist[bind.dst.net_id].value.is_real) {
                    bool has_multiple_drivers = (bind.dst.net_id < net_has_rca_driver.size() && net_has_rca_driver[bind.dst.net_id]) ||
                                                (bind.dst.net_id < net_slice_drive_count.size() && net_slice_drive_count[bind.dst.net_id] > 1);
                    if (has_multiple_drivers) {
                        uint64_t mask = (bind.dst.width >= 64) ? ~0ULL : ((1ULL << bind.dst.width) - 1);
                        uint64_t src_is_z = (~val_to_write.aval) & val_to_write.bval & mask;
                        uint64_t dst_is_known = (~dst_val.bval) & mask;
                        uint64_t preserve = src_is_z & dst_is_known;
                        if (preserve) {
                            val_to_write.aval = (val_to_write.aval & ~preserve) | (dst_val.aval & preserve);
                            val_to_write.bval = (val_to_write.bval & ~preserve) | (dst_val.bval & preserve);
                        }
                    }
                }
                if (val_to_write != dst_val) {
                    size_t tid = (bind.dst.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[bind.dst.net_id] : bind.dst.net_id;
                    engine.evaluator.write_slice(bind.dst, val_to_write);
                    if (tid < engine.netlist.size() && bind.dst.offset < engine.netlist[tid].width) {
                        notify_net_changed(bind.dst.net_id);
                        changed = true;
                    }
                }
            }
            if (prof.enabled) {
                prof.comb_slice_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            }
        }
        for (auto& mbind : engine.memory_bindings) {
            if (!mbind.resolved) {
                auto it_src = engine.memory_map.find(mbind.src);
                auto it_dst = engine.memory_map.find(mbind.dst);
                if (it_src != engine.memory_map.end()) mbind.cached_src = &it_src->second;
                if (it_dst != engine.memory_map.end()) mbind.cached_dst = &it_dst->second;
                mbind.resolved = true;
            }
            if (mbind.cached_src && mbind.cached_dst) {
                auto* src_mem = mbind.cached_src;
                auto* dst_mem = mbind.cached_dst;
                if (src_mem->change_counter != mbind.last_synced_version) {
                    mbind.last_synced_version = src_mem->change_counter;
                    for (size_t i = 0; i < src_mem->words.size() && i < dst_mem->words.size(); ++i) {
                        if (dst_mem->words[i] != src_mem->words[i]) {
                            dst_mem->words[i] = src_mem->words[i];
                            dst_mem->change_counter++;
                            notify_mem_changed();
                            changed = true;
                        }
                    }
                }
            }
        }
        // Continuous assignments targeting memory array words (IEEE 1800-2023 §27)
        if (!dirty_mcas.empty()) {
            std::vector<uint32_t> current_mca_batch;
            current_mca_batch.swap(dirty_mcas);
            for (uint32_t m_idx : current_mca_batch) {
                if (m_idx < mca_enqueued.size()) mca_enqueued[m_idx] = 0;
            }
            for (uint32_t m_idx : current_mca_batch) {
                if (m_idx >= engine.memory_continuous_assigns.size()) continue;
                auto& mca = engine.memory_continuous_assigns[m_idx];
                if (!mca.mem_resolved) {
                    std::string cur_s = mca.scope;
                    while (true) {
                        std::string scoped = cur_s.empty() ? mca.mem_name : (cur_s + "." + mca.mem_name);
                        auto it = engine.memory_map.find(scoped);
                        if (it != engine.memory_map.end()) {
                            mca.cached_mem = &it->second;
                            break;
                        }
                        if (cur_s.empty()) break;
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (!mca.cached_mem) {
                        auto it = engine.memory_map.find(mca.mem_name);
                        if (it != engine.memory_map.end()) {
                            mca.cached_mem = &it->second;
                        }
                    }
                    mca.mem_resolved = true;
                }
                MemoryArray* target_mem = mca.cached_mem;
                if (target_mem != nullptr) {
                    LogicVal idx_val;
                    if (auto idx_node = dynamic_cast<IndexSelectNode*>(mca.index_expr.get())) {
                        idx_val = engine.evaluator.eval_expr(idx_node->msb_expr.get(), mca.scope);
                    } else {
                        idx_val = engine.evaluator.eval_expr(mca.index_expr.get(), mca.scope);
                    }
                    if (!idx_val.is_unknown()) {
                        int64_t addr = (int64_t)idx_val.aval;
                        if (!target_mem->is_valid_index(addr)) continue;
                        LogicVal rhs_val = engine.evaluator.eval_expr(mca.rhs.get(), mca.scope);
                        LogicVal cur_val = target_mem->get_word(addr);
                        if (cur_val.width != target_mem->word_width) {
                            cur_val = LogicOps::cast_width(cur_val, target_mem->word_width, false);
                        }
                        if (mca.bit_width > 0) {
                            uint32_t eff_offset = (mca.bit_offset >= (uint32_t)target_mem->packed_lsb)
                                                ? (mca.bit_offset - (uint32_t)target_mem->packed_lsb)
                                                : mca.bit_offset;
                            LogicVal casted_rhs = LogicOps::cast_width(rhs_val, mca.bit_width, false);
                            LogicVal old_slice = cur_val.extract_slice(eff_offset, mca.bit_width);
                            if (old_slice == casted_rhs) {
                                continue;
                            }
                            cur_val.deposit_slice(eff_offset, mca.bit_width, casted_rhs);
                            target_mem->set_word(addr, cur_val);
                            notify_mem_changed();
                            changed = true;
                        } else {
                            if (!mca.member_name.empty()) {
                                continue;
                            }
                            LogicVal casted_rhs = (rhs_val.width != target_mem->word_width)
                                                ? LogicOps::cast_width(rhs_val, target_mem->word_width, false)
                                                : rhs_val;
                            if (cur_val == casted_rhs) {
                                continue;
                            }
                            target_mem->set_word(addr, casted_rhs);
                            notify_mem_changed();
                            changed = true;
                        }
                    }
                }
            }
        }

        auto write_scalar_net_fast = [&](size_t tid, size_t canon_id, uint64_t na, uint64_t nb) {
            uint32_t w = engine.netlist[tid].width;
            uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
            na &= m;
            nb = engine.netlist[tid].is_2state ? 0ULL : (nb & m);
            auto set_one = [&](size_t id) {
                auto& n = engine.netlist[id];
                n.set_scalar_fast(na, nb);
                sync_net_to_native(id, n, native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
            };
            set_one(tid);
            if (canon_id != tid && canon_id < engine.netlist.size()) set_one(canon_id);
            if (canon_id < engine.alias_members.size()) {
                for (size_t other_id : engine.alias_members[canon_id]) {
                    if (other_id != tid && other_id < engine.netlist.size()) set_one(other_id);
                }
            }
            skip_sync_in_flush = true;
            notify_net_changed(canon_id);
            skip_sync_in_flush = false;
        };

        // 1. Drain and evaluate all dirty_rcas
        if (!dirty_rcas.empty()) {
            changed = true;
            size_t rca_inner_guard = 0;
            while (!dirty_rcas.empty() && rca_inner_guard < 100) {
                rca_inner_guard++;
                current_rca_batch_scratch.clear();
                current_rca_batch_scratch.swap(dirty_rcas);
                auto& current_batch = current_rca_batch_scratch;
                for (uint32_t idx : current_batch) {
                    if (idx < rca_enqueued.size()) rca_enqueued[idx] = 0;
                }
                if (current_batch.size() > 1 && !rca_comb_level.empty()) {
                    std::sort(current_batch.begin(), current_batch.end(), [&](uint32_t a, uint32_t b) {
                        uint32_t la = (a < rca_comb_level.size()) ? rca_comb_level[a] : 0;
                        uint32_t lb = (b < rca_comb_level.size()) ? rca_comb_level[b] : 0;
                        return la < lb;
                    });
                }

                for (size_t b_idx = 0; b_idx < current_batch.size(); ++b_idx) {
                    uint32_t rca_idx = current_batch[b_idx];
                    if (rca_idx >= engine.resolved_continuous_assigns.size()) continue;
                    auto& rca = engine.resolved_continuous_assigns[rca_idx];
                    if (engine.netlist[rca.target.net_id].has_procedural_assign) continue;

                    // Native JIT Fast Path (2-state <=64, 4-state <=64, or wide 65..512-bit)
                    if (native_dispatch.is_active) {
                        size_t canon_id = (rca.target.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[rca.target.net_id] : rca.target.net_id;
                        bool has_mpd = false;
                        if (!engine.module_path_delays.empty()) {
                            for (const auto& mpd : engine.module_path_delays) {
                                if (mpd.dst_net_id == canon_id) { has_mpd = true; break; }
                            }
                        }
                        if (!has_mpd) {
                            uint32_t target_net_id = rca.target.net_id;
                            bool ran_native = false;
                            auto t_rn = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

                            if (rca_idx < native_dispatch.rca_count && native_dispatch.rca_table[rca_idx] != nullptr) {
                                bool has_xz = false;
                                for (const auto& inst : rca.compiled_expr.instructions) {
                                    if ((inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) &&
                                        inst.arg0 < native_bval_mask.size() && native_bval_mask[inst.arg0]) {
                                        has_xz = true;
                                        break;
                                    }
                                }
                                if (!has_xz) {
                                    uint64_t old_u64 = native_nets_u64[target_net_id];
                                    native_dispatch.rca_table[rca_idx](native_nets_u64.data());
                                    uint64_t new_u64 = native_nets_u64[target_net_id];
                                    if (new_u64 != old_u64 || engine.netlist[target_net_id].value.bval != 0) {
                                        write_scalar_net_fast(target_net_id, canon_id, new_u64, 0ULL);
                                    }
                                    ran_native = true;
                                }
                            }
                            if (!ran_native && rca_idx < native_dispatch.rca_4s_count && native_dispatch.rca_4s_table[rca_idx] != nullptr) {
                                uint64_t old_a = native_nets_u64[target_net_id];
                                uint64_t old_b = native_nets_bval[target_net_id];
                                native_dispatch.rca_4s_table[rca_idx](native_nets_u64.data(), native_nets_bval.data());
                                uint64_t new_a = native_nets_u64[target_net_id];
                                uint64_t new_b = native_nets_bval[target_net_id];
                                const auto& tnet = engine.netlist[target_net_id];
                                if (tnet.is_2state) { new_b = 0; }
                                if (new_a != old_a || new_b != old_b || new_a != tnet.value.aval || new_b != tnet.value.bval) {
                                    write_scalar_net_fast(target_net_id, canon_id, new_a, new_b);
                                }
                                ran_native = true;
                            }
                            if (!ran_native && rca_idx < native_dispatch.rca_wide_count && native_dispatch.rca_wide_table[rca_idx] != nullptr) {
                                native_dispatch.rca_wide_table[rca_idx](native_nets_u64.data(), native_nets_bval.data(), native_wide_aval.data(), native_wide_bval.data());
                                const auto& tnet = engine.netlist[target_net_id];
                                bool wide_changed = false;
                                if (tnet.width <= 64) {
                                    uint64_t m = (tnet.width >= 64) ? ~0ULL : ((1ULL << tnet.width) - 1ULL);
                                    uint64_t na = native_nets_u64[target_net_id] & m;
                                    uint64_t nb = tnet.is_2state ? 0ULL : (native_nets_bval[target_net_id] & m);
                                    wide_changed = (na != tnet.value.aval || nb != tnet.value.bval || tnet.value.width != tnet.width);
                                } else {
                                    size_t nw = (tnet.width + 63) / 64;
                                    uint32_t slot = (target_net_id < native_wide_slot.size()) ? native_wide_slot[target_net_id] : UINT32_MAX;
                                    if (slot == UINT32_MAX || tnet.value.wide_aval.size() < nw || tnet.value.width != tnet.width) {
                                        wide_changed = true;
                                    } else {
                                        for (size_t w = 0; w < nw && w < 32; ++w) {
                                            uint32_t cw = (w + 1 == nw && (tnet.width & 63U) != 0) ? (tnet.width & 63U) : 64U;
                                            uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                                            uint64_t na = native_wide_aval[static_cast<size_t>(slot) * 32 + w] & m;
                                            uint64_t nb = tnet.is_2state ? 0ULL : (native_wide_bval[static_cast<size_t>(slot) * 32 + w] & m);
                                            uint64_t ob = (w < tnet.value.wide_bval.size()) ? tnet.value.wide_bval[w] : 0ULL;
                                            if (na != tnet.value.wide_aval[w] || nb != ob) {
                                                wide_changed = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                if (wide_changed) {
                                    LogicVal lval(tnet.width, 0ULL, 0ULL, tnet.is_signed);
                                    if (tnet.width <= 64) {
                                        uint64_t na = native_nets_u64[target_net_id];
                                        uint64_t nb = tnet.is_2state ? 0ULL : native_nets_bval[target_net_id];
                                        lval = LogicVal(tnet.width, na, nb, tnet.is_signed);
                                    } else {
                                        size_t nw = (tnet.width + 63) / 64;
                                        uint32_t slot = (target_net_id < native_wide_slot.size()) ? native_wide_slot[target_net_id] : UINT32_MAX;
                                        if (slot != UINT32_MAX) {
                                            for (size_t w = 0; w < nw && w < 32; ++w) {
                                                lval.wide_aval[w] = native_wide_aval[static_cast<size_t>(slot) * 32 + w];
                                                lval.wide_bval[w] = tnet.is_2state ? 0ULL : native_wide_bval[static_cast<size_t>(slot) * 32 + w];
                                            }
                                        }
                                        lval.mask();
                                    }
                                    engine.netlist[target_net_id].set(lval);
                                    sync_net_to_native(target_net_id, engine.netlist[target_net_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                    if (canon_id != target_net_id && canon_id < engine.netlist.size()) {
                                        engine.netlist[canon_id].set(lval);
                                        sync_net_to_native(canon_id, engine.netlist[canon_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                    }
                                    if (canon_id < engine.alias_members.size()) {
                                        for (size_t other_id : engine.alias_members[canon_id]) {
                                            if (other_id != target_net_id && other_id < engine.netlist.size()) {
                                                engine.netlist[other_id].set(lval);
                                                sync_net_to_native(other_id, engine.netlist[other_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                            }
                                        }
                                    }
                                    notify_net_changed(canon_id);
                                }
                                ran_native = true;
                            }
                            if (!ran_native && current_sim_time > 0 && rca_idx < native_dispatch.ast_rca_count && native_dispatch.ast_rca_table[rca_idx] != nullptr) {
                                native_dispatch.ast_rca_table[rca_idx](&engine, const_cast<ResolvedContinuousAssign*>(&rca));
                                ran_native = true;
                            }
                            if (ran_native) {
                                if (prof.enabled) {
                                    prof.rca_native_calls++;
                                    prof.comb_rca_native_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rn).count();
                                }
                                continue;
                            }
                        }
                    }

                    auto eval_driver = [&](const ContinuousAssignDriver& drv) -> LogicVal {
                        if (drv.is_gate) {
                            return engine.evaluator.eval_gate(engine.gates[drv.gate_idx]);
                        } else {
                            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(drv.rhs)) {
                                std::string tname = engine.netlist[rca.target.net_id].type_name;
                                if (tname.empty()) {
                                    std::string nname = engine.netlist[rca.target.net_id].name;
                                    if (engine.var_to_struct_type.count(nname)) tname = engine.var_to_struct_type.at(nname);
                                }
                                if (!tname.empty()) {
                                    if (const PackedStructType* st = engine.evaluator.get_expr_eval().find_struct_type(tname, drv.scope)) {
                                        if (rca.target.width == st->total_width) {
                                            return engine.evaluator.get_expr_eval().eval_struct_pattern(ucat, *st, drv.scope);
                                        } else if (rca.target.width > st->total_width && st->total_width > 0 && rca.target.width % st->total_width == 0) {
                                            uint32_t num_elems = rca.target.width / st->total_width;
                                            LogicVal packed_arr(rca.target.width, 0, 0);
                                            for (size_t i = 0; i < num_elems && i < ucat->elements.size(); ++i) {
                                                ExpressionNode* e_node = ucat->elements[i].get();
                                                if (auto pm = dynamic_cast<PatternMemberNode*>(e_node)) {
                                                    e_node = pm->value.get();
                                                }
                                                LogicVal elem_val;
                                                if (auto sub_uc = dynamic_cast<UnpackedConcatNode*>(e_node)) {
                                                    elem_val = engine.evaluator.get_expr_eval().eval_struct_pattern(sub_uc, *st, drv.scope);
                                                } else {
                                                    elem_val = engine.evaluator.eval_expr(e_node, drv.scope);
                                                }
                                                elem_val = LogicOps::cast_width(elem_val, st->total_width, false);
                                                uint32_t slice_offset = (num_elems - 1 - i) * st->total_width;
                                                packed_arr.deposit_slice(slice_offset, st->total_width, elem_val);
                                            }
                                            return packed_arr;
                                        }
                                    }
                                }
                            }
                            LogicVal d_res = engine.evaluator.eval_expr(drv.rhs, drv.scope);
                            if (d_res.is_unpacked && !d_res.unpacked_elements.empty()) {
                                uint32_t tot_w = 0;
                                for (const auto& e : d_res.unpacked_elements) tot_w += e.width;
                                uint32_t pack_w = std::max(tot_w, rca.target.width);
                                LogicVal packed(pack_w, 0, 0);
                                uint32_t cur_off = pack_w;
                                for (const auto& e : d_res.unpacked_elements) {
                                    if (cur_off >= e.width) cur_off -= e.width;
                                    else cur_off = 0;
                                    packed.deposit_slice(cur_off, e.width, e);
                                }
                                return packed;
                            }
                            return d_res;
                        }
                    };

                    LogicVal resolved;
                    bool computed = false;

                    if (rca.compiled_expr.is_compiled) {
                        auto t_rbc = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                        if (rca.compiled_expr.is_pure_2state_64 && rca.target.width <= 64) {
                            uint64_t res_u64 = 0;
                            if (execute_bytecode_2state_64(rca.compiled_expr, res_u64)) {
                                if (rca.compiled_expr.result_signed && rca.compiled_expr.result_width > 0 && rca.compiled_expr.result_width < rca.target.width) {
                                    if ((res_u64 >> (rca.compiled_expr.result_width - 1)) & 1ULL) {
                                        uint64_t sign_mask = (~0ULL) << rca.compiled_expr.result_width;
                                        res_u64 |= sign_mask;
                                    }
                                }
                                uint64_t mask = (rca.target.width >= 64) ? ~0ULL : ((1ULL << rca.target.width) - 1);
                                res_u64 &= mask;
                                const auto& cur_net = engine.netlist[rca.target.net_id];
                                if (rca.target.offset == 0 && rca.target.width == cur_net.width) {
                                    if (cur_net.value.is_clean_2state_64() && cur_net.value.aval == res_u64) {
                                        continue;
                                    }
                                }
                                resolved = LogicVal::from_u64_2state(res_u64, rca.target.width, engine.netlist[rca.target.net_id].is_signed);
                                computed = true;
                            }
                        }
                        if (!computed) {
                            resolved = execute_bytecode_logicval(rca.compiled_expr);
                            if (resolved.width != rca.target.width || resolved.is_signed != engine.netlist[rca.target.net_id].is_signed) {
                                resolved = LogicOps::cast_width(resolved, rca.target.width, engine.netlist[rca.target.net_id].is_signed);
                            }
                            computed = true;
                            if (prof.enabled) {
                                prof.rca_bc_calls++;
                                prof.comb_rca_bc_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rbc).count();
                            }
                        }
                    }

                    if (!computed) {
                        auto t_rast = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                        if (rca.drivers.empty()) {
                            resolved = LogicVal::make_z(rca.target.width);
                        } else if (rca.drivers.size() == 1) {
                            resolved = eval_driver(rca.drivers[0]);
                            resolved = (engine.netlist[rca.target.net_id].type_name == "real" || engine.netlist[rca.target.net_id].type_name == "shortreal")
                                ? resolved
                                : LogicOps::cast_width(resolved, rca.target.width, engine.netlist[rca.target.net_id].is_signed);
                        } else {
                            resolved = eval_driver(rca.drivers[0]);
                            resolved = (engine.netlist[rca.target.net_id].type_name == "real" || engine.netlist[rca.target.net_id].type_name == "shortreal")
                                ? resolved
                                : LogicOps::cast_width(resolved, rca.target.width, engine.netlist[rca.target.net_id].is_signed);
                            NetKind kind = engine.netlist[rca.target.net_id].kind;
                            for (size_t i = 1; i < rca.drivers.size(); ++i) {
                                LogicVal d_val = eval_driver(rca.drivers[i]);
                                d_val = (engine.netlist[rca.target.net_id].type_name == "real" || engine.netlist[rca.target.net_id].type_name == "shortreal")
                                    ? d_val
                                    : LogicOps::cast_width(d_val, rca.target.width, engine.netlist[rca.target.net_id].is_signed);
                                resolved = LogicOps::resolve_net(kind, resolved, d_val);
                            }
                        }
                        if (prof.enabled) {
                            double dt_r = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rast).count();
                            prof.rca_ast_calls++;
                            prof.comb_rca_ast_ms += dt_r;
                            if (prof.audit_hot_procs) {
                                auto& entry = prof.hot_rca_ast[rca_idx];
                                entry.first++;
                                entry.second += dt_r;
                            }
                        }
                    }

                    LogicVal cur = engine.evaluator.read_slice(rca.target);
                    if (cur != resolved) {
                        size_t target_id = (rca.target.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[rca.target.net_id] : rca.target.net_id;

                        bool has_path_delay = false;
                        uint64_t min_delay = UINT64_MAX;
                        for (const auto& mpd : engine.module_path_delays) {
                            if (mpd.dst_net_id == target_id) {
                                if (engine.netlist[mpd.src_net_id].changed_in_current_sim_time) {
                                    bool cond_met = true;
                                    if (mpd.cond_expr) {
                                        LogicVal cval = engine.evaluator.eval_expr(mpd.cond_expr, mpd.scope);
                                        cond_met = cval.to_bool();
                                    }
                                    if (cond_met) {
                                        has_path_delay = true;
                                        if (mpd.delay_ticks < min_delay) {
                                            min_delay = mpd.delay_ticks;
                                        }
                                    }
                                }
                            }
                        }

                        if (has_path_delay && min_delay > 0) {
                            uint64_t target_time = current_sim_time + min_delay;
                            pending_specify_events[target_id] = {target_id, resolved, target_time};
                            time_wheel.schedule(target_time, UINT32_MAX);
                            continue;
                        }

                        if (pending_specify_events.find(target_id) != pending_specify_events.end()) {
                            continue;
                        }

                        engine.evaluator.write_slice(rca.target, resolved);
                        notify_net_changed(target_id);
                    } else {
                        size_t target_id = (rca.target.net_id < engine.canonical_net_map.size()) ? engine.canonical_net_map[rca.target.net_id] : rca.target.net_id;
                        pending_specify_events.erase(target_id);
                    }
                }
            }
            if (rca_inner_guard >= 100) {
                for (uint32_t idx : dirty_rcas) {
                    if (idx < rca_enqueued.size()) rca_enqueued[idx] = 0;
                }
                dirty_rcas.clear();
            }
        }
        // 4. Procedural Continuous Assignments
        if (!engine.procedural_assign_active_nets.empty()) {
            for (size_t net_idx : engine.procedural_assign_active_nets) {
                auto& net = engine.netlist[net_idx];
                if (net.has_procedural_assign && net.procedural_assign_rhs) {
                    LogicVal val = engine.evaluator.eval_expr(net.procedural_assign_rhs, net.procedural_assign_scope);
                    LogicVal casted = (net.type_name == "real" || net.type_name == "shortreal")
                        ? val
                        : LogicOps::cast_width(val, net.width, net.is_signed && val.is_signed);
                    if (net.is_2state || net.type_name == "bit" || net.type_name == "byte" || net.type_name == "shortint" || net.type_name == "int" || net.type_name == "longint") {
                        casted.coerce_to_2state();
                    }
                    if (net.value != casted) {
                        net.set(casted);
                        notify_net_changed(net_idx);
                        changed = true;
                    }
                }
            }
        }

        // 5. Drain and evaluate all dirty_comb_procs
        if (!dirty_comb_procs.empty()) {
            changed = true;
            current_comb_batch_scratch.clear();
            current_comb_batch_scratch.swap(dirty_comb_procs);
            auto& current_comb_batch = current_comb_batch_scratch;
            for (uint32_t pid : current_comb_batch) {
                if (pid < comb_proc_enqueued.size()) comb_proc_enqueued[pid] = 0;
            }
            if (current_comb_batch.size() > 1 && !proc_comb_level.empty()) {
                std::sort(current_comb_batch.begin(), current_comb_batch.end(), [&](uint32_t a, uint32_t b) {
                    uint32_t la = (a < proc_comb_level.size()) ? proc_comb_level[a] : 0;
                    uint32_t lb = (b < proc_comb_level.size()) ? proc_comb_level[b] : 0;
                    return la < lb;
                });
            }

            for (uint32_t pid : current_comb_batch) {
                if (pid >= engine.processes.size()) continue;
                current_running_comb_proc = pid;
                pending_comb_rt_violations.erase(pid);
                auto& bp = engine.processes[pid];
                if (native_dispatch.is_active) {
                    bool ran_proc = false;
                    auto t_pn = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    if (pid < native_dispatch.proc_count && native_dispatch.proc_table[pid] != nullptr) {
                        bool has_xz = false;
                        for (const auto& inst : bp.compiled_body.instructions) {
                            if ((inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) &&
                                inst.arg0 < native_bval_mask.size() && native_bval_mask[inst.arg0]) {
                                has_xz = true;
                                break;
                            }
                        }
                        if (!has_xz) {
                            uint64_t old_vals[32];
                            size_t num_targets = std::min((size_t)32, bp.comb_target_nets.size());
                            for (size_t k = 0; k < num_targets; ++k) {
                                old_vals[k] = native_nets_u64[bp.comb_target_nets[k]];
                            }
                            native_dispatch.proc_table[pid](native_nets_u64.data());
                            for (size_t k = 0; k < num_targets; ++k) {
                                uint32_t tid = bp.comb_target_nets[k];
                                uint64_t new_val = native_nets_u64[tid];
                                if (new_val != old_vals[k] || engine.netlist[tid].value.bval != 0) {
                                    size_t canon_id = (tid < engine.canonical_net_map.size()) ? engine.canonical_net_map[tid] : tid;
                                    write_scalar_net_fast(tid, canon_id, new_val, 0ULL);
                                }
                            }
                            ran_proc = true;
                        }
                    }
                    if (!ran_proc && pid < native_dispatch.proc_4s_count && native_dispatch.proc_4s_table[pid] != nullptr) {
                        uint64_t old_a[32], old_b[32];
                        size_t num_targets = std::min((size_t)32, bp.comb_target_nets.size());
                        for (size_t k = 0; k < num_targets; ++k) {
                            old_a[k] = native_nets_u64[bp.comb_target_nets[k]];
                            old_b[k] = native_nets_bval[bp.comb_target_nets[k]];
                        }
                        native_dispatch.proc_4s_table[pid](native_nets_u64.data(), native_nets_bval.data());
                        for (size_t k = 0; k < num_targets; ++k) {
                            uint32_t tid = bp.comb_target_nets[k];
                            uint64_t na = native_nets_u64[tid];
                            uint64_t nb = engine.netlist[tid].is_2state ? 0ULL : native_nets_bval[tid];
                            if (na != old_a[k] || nb != old_b[k] || na != engine.netlist[tid].value.aval || nb != engine.netlist[tid].value.bval) {
                                size_t canon_id = (tid < engine.canonical_net_map.size()) ? engine.canonical_net_map[tid] : tid;
                                write_scalar_net_fast(tid, canon_id, na, nb);
                            }
                        }
                        ran_proc = true;
                    }
                    if (!ran_proc && pid < native_dispatch.proc_wide_count && native_dispatch.proc_wide_table[pid] != nullptr) {
                        native_dispatch.proc_wide_table[pid](native_nets_u64.data(), native_nets_bval.data(), native_wide_aval.data(), native_wide_bval.data());
                        size_t num_targets = std::min((size_t)32, bp.comb_target_nets.size());
                        for (size_t k = 0; k < num_targets; ++k) {
                            uint32_t tid = bp.comb_target_nets[k];
                            const auto& tnet = engine.netlist[tid];
                            bool wide_changed = false;
                            if (tnet.width <= 64) {
                                uint64_t m = (tnet.width >= 64) ? ~0ULL : ((1ULL << tnet.width) - 1ULL);
                                uint64_t na = native_nets_u64[tid] & m;
                                uint64_t nb = tnet.is_2state ? 0ULL : (native_nets_bval[tid] & m);
                                wide_changed = (na != tnet.value.aval || nb != tnet.value.bval || tnet.value.width != tnet.width);
                            } else {
                                size_t nw = (tnet.width + 63) / 64;
                                uint32_t slot = (tid < native_wide_slot.size()) ? native_wide_slot[tid] : UINT32_MAX;
                                if (slot == UINT32_MAX || tnet.value.wide_aval.size() < nw || tnet.value.width != tnet.width) {
                                    wide_changed = true;
                                } else {
                                    for (size_t w = 0; w < nw && w < 32; ++w) {
                                        uint32_t cw = (w + 1 == nw && (tnet.width & 63U) != 0) ? (tnet.width & 63U) : 64U;
                                        uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                                        uint64_t na = native_wide_aval[static_cast<size_t>(slot) * 32 + w] & m;
                                        uint64_t nb = tnet.is_2state ? 0ULL : (native_wide_bval[static_cast<size_t>(slot) * 32 + w] & m);
                                        uint64_t ob = (w < tnet.value.wide_bval.size()) ? tnet.value.wide_bval[w] : 0ULL;
                                        if (na != tnet.value.wide_aval[w] || nb != ob) {
                                            wide_changed = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (wide_changed) {
                                LogicVal lval(tnet.width, 0ULL, 0ULL, tnet.is_signed);
                                if (tnet.width <= 64) {
                                    lval = LogicVal(tnet.width, native_nets_u64[tid], tnet.is_2state ? 0ULL : native_nets_bval[tid], tnet.is_signed);
                                } else {
                                    size_t nw = (tnet.width + 63) / 64;
                                    uint32_t slot = (tid < native_wide_slot.size()) ? native_wide_slot[tid] : UINT32_MAX;
                                    if (slot != UINT32_MAX) {
                                        for (size_t w = 0; w < nw && w < 32; ++w) {
                                            lval.wide_aval[w] = native_wide_aval[static_cast<size_t>(slot) * 32 + w];
                                            lval.wide_bval[w] = tnet.is_2state ? 0ULL : native_wide_bval[static_cast<size_t>(slot) * 32 + w];
                                        }
                                    }
                                    lval.mask();
                                }
                                size_t canon_id = (tid < engine.canonical_net_map.size()) ? engine.canonical_net_map[tid] : tid;
                                engine.netlist[tid].set(lval);
                                sync_net_to_native(tid, engine.netlist[tid], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                if (canon_id != tid && canon_id < engine.netlist.size()) {
                                    engine.netlist[canon_id].set(lval);
                                    sync_net_to_native(canon_id, engine.netlist[canon_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                }
                                if (canon_id < engine.alias_members.size()) {
                                    for (size_t other_id : engine.alias_members[canon_id]) {
                                        if (other_id != tid && other_id < engine.netlist.size()) {
                                            engine.netlist[other_id].set(lval);
                                            sync_net_to_native(other_id, engine.netlist[other_id], native_nets_u64, native_nets_bval, native_wide_aval, native_wide_bval, native_bval_mask, native_wide_slot);
                                        }
                                    }
                                }
                                notify_net_changed(canon_id);
                            }
                        }
                        ran_proc = true;
                    }
                    if (!ran_proc && current_sim_time > 0 && pid < native_dispatch.ast_proc_count && native_dispatch.ast_proc_table[pid] != nullptr) {
                        native_dispatch.ast_proc_table[pid](&engine, const_cast<BoundProcess*>(&bp));
                        ran_proc = true;
                    }
                    if (ran_proc) {
                        current_running_comb_proc = UINT32_MAX;
    ++comb_proc_save_gen;
    if (comb_proc_save_gen == 0) {
        std::fill(comb_proc_saved_gen.begin(), comb_proc_saved_gen.end(), 0);
        comb_proc_save_gen = 1;
    }
                        if (!comb_proc_target_saves.empty()) {
                            skip_sync_in_flush = true;
                            flush_comb_proc_target_saves();
                            skip_sync_in_flush = false;
                        }
                        if (prof.enabled) {
                            double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_pn).count();
                            prof.proc_native_calls++;
                            prof.comb_proc_native_ms += dt;
                            if (prof.audit_hot_procs) {
                                auto& entry = prof.hot_proc_native[pid];
                                entry.first++;
                                entry.second += dt;
                            }
                        }
                        continue;
                    }
                }
                auto t_pfb = prof.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                if (bp.is_pure_fast_proc) {
                    engine.evaluator.execute_fast_assignments(bp);
                } else if (bp.is_bytecode_compiled) {
                    execute_comb_proc_bytecode(bp);
                } else {
                    ProcessContextGuard ctx_guard(engine, pid);
                    for (auto& stmt : bp.proc->body) {
                        engine.evaluator.execute_statement(stmt.get(), bp);
                    }
                }
                flush_comb_proc_target_saves();
                current_running_comb_proc = UINT32_MAX;
    ++comb_proc_save_gen;
    if (comb_proc_save_gen == 0) {
        std::fill(comb_proc_saved_gen.begin(), comb_proc_saved_gen.end(), 0);
        comb_proc_save_gen = 1;
    }
                if (prof.enabled) {
                    double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_pfb).count();
                    if (bp.is_bytecode_compiled || bp.is_pure_fast_proc) {
                        prof.proc_bc_calls++;
                        prof.comb_proc_bc_ms += dt;
                    } else {
                        prof.proc_ast_calls++;
                        prof.comb_proc_ast_ms += dt;
                        if (prof.audit_hot_procs) {
                            auto& entry = prof.hot_proc_ast[pid];
                            entry.first++;
                            entry.second += dt;
                        }
                    }
                }
            }
        }

        if (topo_dirty || !dirty_rcas.empty() || !dirty_comb_procs.empty() || !dirty_slice_bindings.empty() || !dirty_mcas.empty()) {
            changed = true;
        }

    }


    static uint64_t last_hang_check_time = UINT64_MAX;
    static size_t consecutive_delta_limits = 0;

    if (iters >= max_delta_cycles) {
        if (current_sim_time > 0 && current_sim_time == last_hang_check_time) {
            consecutive_delta_limits++;
            if (consecutive_delta_limits >= 100) {
                std::cerr << "\n[CAS-FATAL-WATCHDOG] Simulation deadlocked at time " 
                          << current_sim_time << " ns! " << consecutive_delta_limits << " consecutive delta cycle limits reached without time progression.\n";
                std::cerr << "Aborting simulation to prevent hang.\n";
                std::exit(2);
            }
        } else {
            last_hang_check_time = current_sim_time;
            consecutive_delta_limits = (current_sim_time > 0) ? 1 : 0;
        }

        if (!memory_fastpath.bus.is_valid) {
            if (auto os = engine.get_sim_log()) {
                *os << "[StratifiedScheduler] Warning: Delta cycle limit (" << max_delta_cycles
                    << ") reached in propagate_comb() at T=" << current_sim_time << " ns; breaking potential combinational loop.\n";
            } else {
                std::cerr << "[StratifiedScheduler] Warning: Delta cycle limit (" << max_delta_cycles
                          << ") reached in propagate_comb() at T=" << current_sim_time << " ns; breaking potential combinational loop.\n";
            }
        }
        for (uint32_t idx : dirty_rcas) {
            if (idx < rca_enqueued.size()) rca_enqueued[idx] = 0;
        }
        dirty_rcas.clear();
        for (uint32_t pid : dirty_comb_procs) {
            if (pid < comb_proc_enqueued.size()) comb_proc_enqueued[pid] = 0;
        }
        dirty_comb_procs.clear();
        for (uint32_t s_idx : dirty_slice_bindings) {
            if (s_idx < slice_binding_enqueued.size()) slice_binding_enqueued[s_idx] = 0;
        }
        dirty_slice_bindings.clear();
    } else {
        consecutive_delta_limits = 0;
    }
    if (!pending_comb_rt_violations.empty()) {
        for (const auto& [pid, msgs] : pending_comb_rt_violations) {
            (void)pid;
            for (const auto& m : msgs) {
                std::cerr << m;
            }
        }
        pending_comb_rt_violations.clear();
    }
    comb_dirty = false;
    if (prof.enabled) {
        prof.propagate_comb_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_pc_start).count();
    }
}

