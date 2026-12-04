#include "../include/engine.hpp"
#include "../include/frontend/lexer.hpp"
#include "../include/kernel/logic_ops.hpp"
#include "../include/kernel/codegen.hpp"
#include <algorithm>
#ifndef _WIN32
#include <unistd.h>
#endif

struct FuncSensContext {
    std::unordered_set<std::string> visited_fn_names;
    std::unordered_set<std::string> shadowed_names;
    std::vector<std::string>* read_mems = nullptr;
};

static size_t resolve_hierarchical_net_id(const Engine& engine, const std::string& scope, const std::string& name) {
    size_t raw_nid = engine.get_net_id(scope, name);
    if (raw_nid != (size_t)-1 || name.find('.') == std::string::npos) {
        return raw_nid;
    }
    size_t dpos = name.rfind('.');
    while (dpos != std::string::npos && dpos > 0) {
        std::string base = name.substr(0, dpos);
        raw_nid = engine.get_net_id(scope, base);
        if (raw_nid != (size_t)-1) return raw_nid;
        if (dpos == 0) break;
        dpos = name.rfind('.', dpos - 1);
    }
    return (size_t)-1;
}

static void collect_read_nets_internal(const ExpressionNode* expr, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids, bool& out_reads_mem, FuncSensContext* ctx = nullptr);
static void collect_stmt_read_nets(const StatementNode* stmt, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids, bool& out_reads_mem, FuncSensContext* ctx = nullptr);

static void collect_read_nets(const ExpressionNode* expr, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids) {
    bool dummy = false;
    collect_read_nets_internal(expr, scope, engine, out_net_ids, dummy, nullptr);
}
void collect_read_nets(const ExpressionNode* expr, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids, bool& out_reads_mem) {
    collect_read_nets_internal(expr, scope, engine, out_net_ids, out_reads_mem, nullptr);
}
static void collect_read_nets_internal(const ExpressionNode* expr, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids, bool& out_reads_mem, FuncSensContext* ctx) {
    if (!expr) return;

    if (auto id = dynamic_cast<const IdentifierNode*>(expr)) {
        if (ctx && ctx->shadowed_names.count(id->name)) {
            return;
        }
        if (id->is_bound) {
            if (id->cached_net_id != UINT32_MAX) {
                out_net_ids.push_back(id->cached_net_id);
            }
            return;
        }
        if (auto mname = engine.resolve_memory_name(scope, id->name); !mname.empty()) {
            out_reads_mem = true;
            if (ctx && ctx->read_mems) ctx->read_mems->push_back(mname);
        }
        size_t exact_nid = engine.get_net_id(scope, id->name);
        size_t raw_nid = (exact_nid != (size_t)-1) ? exact_nid : resolve_hierarchical_net_id(engine, scope, id->name);
        if (raw_nid != (size_t)-1) {
            size_t canon = engine.get_canonical_net_id(raw_nid);
            if (exact_nid != (size_t)-1) {
                id->cached_net_id = (uint32_t)canon;
                id->is_bound = true;
            }
            out_net_ids.push_back((uint32_t)canon);
        }
        return;
    }

    if (auto idx = dynamic_cast<const IndexSelectNode*>(expr)) {
        if (ctx && ctx->shadowed_names.count(idx->name)) {
            if (idx->msb_expr) collect_read_nets_internal(idx->msb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            if (idx->lsb_expr) collect_read_nets_internal(idx->lsb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            if (idx->bit_msb_expr) collect_read_nets_internal(idx->bit_msb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            if (idx->bit_lsb_expr) collect_read_nets_internal(idx->bit_lsb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            for (const auto& extra : idx->extra_indices) {
                if (extra) collect_read_nets_internal(extra.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            }
            return;
        }
        if (idx->is_bound) {
            if (idx->cached_net_id != UINT32_MAX) {
                out_net_ids.push_back(idx->cached_net_id);
            }
        } else {
            if (auto mname = engine.resolve_memory_name(scope, idx->name); !mname.empty()) {
                out_reads_mem = true;
                if (ctx && ctx->read_mems) ctx->read_mems->push_back(mname);
            }
            size_t exact_nid = engine.get_net_id(scope, idx->name);
            size_t raw_nid = (exact_nid != (size_t)-1) ? exact_nid : resolve_hierarchical_net_id(engine, scope, idx->name);
            if (raw_nid == (size_t)-1) {
                auto dpos = idx->name.find('.');
                if (dpos != std::string::npos) {
                    raw_nid = engine.get_net_id(scope, idx->name.substr(0, dpos));
                }
            }
            if (raw_nid != (size_t)-1) {
                size_t canon = engine.get_canonical_net_id(raw_nid);
                if (exact_nid != (size_t)-1) {
                    idx->cached_net_id = (uint32_t)canon;
                    idx->is_bound = true;
                }
                out_net_ids.push_back((uint32_t)canon);
            }
        }
        if (idx->index_expr) collect_read_nets_internal(idx->index_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (idx->msb_expr) collect_read_nets_internal(idx->msb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (idx->lsb_expr) collect_read_nets_internal(idx->lsb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (idx->bit_msb_expr) collect_read_nets_internal(idx->bit_msb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (idx->bit_lsb_expr) collect_read_nets_internal(idx->bit_lsb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& extra : idx->extra_indices) {
            if (extra) collect_read_nets_internal(extra.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto mem = dynamic_cast<const MemberAccessNode*>(expr)) {
        if (mem->is_bound) {
            if (mem->cached_net_id != UINT32_MAX) {
                out_net_ids.push_back(mem->cached_net_id);
            }
        } else {
            if (auto mname = engine.resolve_memory_name(scope, mem->var_name); !mname.empty()) {
                out_reads_mem = true;
                if (ctx && ctx->read_mems) ctx->read_mems->push_back(mname);
            }
            std::string full_name = mem->var_name + "." + mem->member_name;
            if (mem->index_expr) {
                if (auto num = dynamic_cast<const NumberNode*>(mem->index_expr.get())) {
                    full_name = mem->var_name + "[" + std::to_string(num->aval) + "]." + mem->member_name;
                }
            }
            size_t exact_nid = engine.get_net_id(scope, full_name);
            size_t raw_nid = (exact_nid != (size_t)-1) ? exact_nid : resolve_hierarchical_net_id(engine, scope, full_name);
            if (raw_nid == (size_t)-1) {
                raw_nid = engine.get_net_id(scope, mem->var_name);
            }
            if (raw_nid == (size_t)-1) {
                auto dpos = mem->var_name.find('.');
                if (dpos != std::string::npos) {
                    std::string base = mem->var_name.substr(0, dpos);
                    if (auto mname = engine.resolve_memory_name(scope, base); !mname.empty()) {
                        out_reads_mem = true;
                        if (ctx && ctx->read_mems) ctx->read_mems->push_back(mname);
                    }
                    raw_nid = engine.get_net_id(scope, base);
                }
            }
            if (raw_nid != (size_t)-1) {
                size_t canon = engine.get_canonical_net_id(raw_nid);
                if (exact_nid != (size_t)-1) {
                    mem->cached_net_id = (uint32_t)canon;
                    mem->is_bound = true;
                }
                out_net_ids.push_back((uint32_t)canon);
            }
        }
        if (mem->index_expr) collect_read_nets_internal(mem->index_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (mem->member_msb_expr) collect_read_nets_internal(mem->member_msb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (mem->member_lsb_expr) collect_read_nets_internal(mem->member_lsb_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto un = dynamic_cast<const UnaryOpNode*>(expr)) {
        collect_read_nets_internal(un->operand.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto bin = dynamic_cast<const BinaryOpNode*>(expr)) {
        collect_read_nets_internal(bin->lhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(bin->rhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto tern = dynamic_cast<const TernaryOpNode*>(expr)) {
        collect_read_nets_internal(tern->condition.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(tern->true_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(tern->false_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto cat = dynamic_cast<const ConcatNode*>(expr)) {
        for (const auto& elem : cat->elements) {
            collect_read_nets_internal(elem.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto ucat = dynamic_cast<const UnpackedConcatNode*>(expr)) {
        for (const auto& elem : ucat->elements) {
            collect_read_nets_internal(elem.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto pm = dynamic_cast<const PatternMemberNode*>(expr)) {
        if (pm->value) collect_read_nets_internal(pm->value.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto rep = dynamic_cast<const ReplicateNode*>(expr)) {
        collect_read_nets_internal(rep->count_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(rep->target_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sc = dynamic_cast<const StreamingConcatNode*>(expr)) {
        if (sc->slice_size) collect_read_nets_internal(sc->slice_size.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& elem : sc->stream_items) {
            collect_read_nets_internal(elem.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto fn = dynamic_cast<const FunctionCallNode*>(expr)) {
        for (const auto& arg : fn->args) {
            collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        std::string scoped_fn = scope.empty() ? fn->func_name : (scope + "." + fn->func_name);
        FuncSensContext local_ctx;
        FuncSensContext* act_ctx = ctx ? ctx : &local_ctx;
        if (act_ctx->visited_fn_names.count(scoped_fn) || act_ctx->visited_fn_names.count(fn->func_name)) {
            return;
        }
        act_ctx->visited_fn_names.insert(scoped_fn);
        act_ctx->visited_fn_names.insert(fn->func_name);

        const FunctionNode* target_fn = engine.find_function(scoped_fn);
        if (!target_fn) {
            target_fn = engine.find_function(fn->func_name);
        }
        if (target_fn) {
            std::string fn_scope = target_fn->scope.empty() ? scope : target_fn->scope;
            for (size_t i = fn->args.size(); i < target_fn->inputs.size(); ++i) {
                if (target_fn->inputs[i].default_value) {
                    collect_read_nets_internal(target_fn->inputs[i].default_value.get(), fn_scope, engine, out_net_ids, out_reads_mem, act_ctx);
                }
            }
            std::vector<std::string> added_shadows;
            if (act_ctx->shadowed_names.insert(target_fn->name).second) {
                added_shadows.push_back(target_fn->name);
            }
            for (const auto& p : target_fn->inputs) {
                if (act_ctx->shadowed_names.insert(p.name).second) {
                    added_shadows.push_back(p.name);
                }
            }
            for (const auto& s : target_fn->get_body()) {
                collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, act_ctx);
            }
            for (const auto& sname : added_shadows) {
                act_ctx->shadowed_names.erase(sname);
            }
        }
        return;
    }

    if (auto mc = dynamic_cast<const MethodCallNode*>(expr)) {
        size_t raw_nid = engine.get_net_id(scope, mc->var_name);
        if (raw_nid != (size_t)-1) {
            size_t canon = engine.get_canonical_net_id(raw_nid);
            out_net_ids.push_back((uint32_t)canon);
        }
        if (mc->target_expr) collect_read_nets_internal(mc->target_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& arg : mc->args) collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (mc->with_expr) collect_read_nets_internal(mc->with_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }
    if (auto smc = dynamic_cast<const StaticMethodCallNode*>(expr)) {
        for (const auto& arg : smc->args) {
            collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        std::string full_fn = smc->class_type_name + "::" + smc->method_name;
        const FunctionNode* target_fn = engine.find_function(full_fn);
        if (!target_fn) target_fn = engine.find_function(smc->method_name);
        if (target_fn) {
            FuncSensContext local_ctx;
            FuncSensContext* act_ctx = ctx ? ctx : &local_ctx;
            if (!act_ctx->visited_fn_names.count(full_fn)) {
                act_ctx->visited_fn_names.insert(full_fn);
                std::vector<std::string> added_shadows;
                if (act_ctx->shadowed_names.insert(target_fn->name).second) added_shadows.push_back(target_fn->name);
                for (const auto& p : target_fn->inputs) {
                    if (act_ctx->shadowed_names.insert(p.name).second) added_shadows.push_back(p.name);
                }
                for (const auto& s : target_fn->get_body()) {
                    collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, act_ctx);
                }
                for (const auto& sname : added_shadows) act_ctx->shadowed_names.erase(sname);
            }
        }
        return;
    }

    if (auto cast_expr = dynamic_cast<const CastNode*>(expr)) {
        collect_read_nets_internal(cast_expr->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto scast = dynamic_cast<const StaticCastExprNode*>(expr)) {
        collect_read_nets_internal(scast->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sys_cast = dynamic_cast<const SysCastCallNode*>(expr)) {
        if (sys_cast->dest_expr) collect_read_nets_internal(sys_cast->dest_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (sys_cast->src_expr) collect_read_nets_internal(sys_cast->src_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto ins = dynamic_cast<const InsideNode*>(expr)) {
        if (ins->target) collect_read_nets_internal(ins->target.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& r : ins->ranges) {
            if (r.low) collect_read_nets_internal(r.low.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            if (r.high) collect_read_nets_internal(r.high.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto clog = dynamic_cast<const Clog2Node*>(expr)) {
        collect_read_nets_internal(clog->operand.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto cb = dynamic_cast<const CountBitsNode*>(expr)) {
        if (cb->target_expr) collect_read_nets_internal(cb->target_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& c : cb->control_bits) {
            collect_read_nets_internal(c.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto vi = dynamic_cast<const VectorIntrinsicNode*>(expr)) {
        collect_read_nets_internal(vi->operand.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sf = dynamic_cast<const SFormatfNode*>(expr)) {
        for (const auto& arg : sf->args) {
            collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto aq = dynamic_cast<const ArrayQueryNode*>(expr)) {
        if (aq->array_expr) collect_read_nets_internal(aq->array_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto adq = dynamic_cast<const ArrayDimensionQueryNode*>(expr)) {
        if (adq->target) collect_read_nets_internal(adq->target.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto abq = dynamic_cast<const ArrayBoundQueryNode*>(expr)) {
        if (abq->target) collect_read_nets_internal(abq->target.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (abq->dimension_expr) collect_read_nets_internal(abq->dimension_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto lc = dynamic_cast<const LetCallNode*>(expr)) {
        for (const auto& a : lc->args) collect_read_nets_internal(a.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sfn = dynamic_cast<const SysSampledFuncNode*>(expr)) {
        if (sfn->expr) collect_read_nets_internal(sfn->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (sfn->num_cycles_expr) collect_read_nets_internal(sfn->num_cycles_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto scat = dynamic_cast<const SequenceConcatNode*>(expr)) {
        for (const auto& elem : scat->elements) {
            if (elem.expr) collect_read_nets_internal(elem.expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto smatch = dynamic_cast<const SequenceMatchItemNode*>(expr)) {
        if (smatch->expr) collect_read_nets_internal(smatch->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& ma : smatch->match_assignments) {
            if (ma.expr) collect_read_nets_internal(ma.expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }
}

static void collect_stmt_read_nets(const StatementNode* stmt, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids, bool& out_reads_mem, FuncSensContext* ctx) {
    if (!stmt) return;

    if (auto if_s = dynamic_cast<const IfStatementNode*>(stmt)) {
        collect_read_nets_internal(if_s->condition.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& s : if_s->then_branch) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& s : if_s->else_branch) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto blk = dynamic_cast<const BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto cs = dynamic_cast<const CaseStatementNode*>(stmt)) {
        collect_read_nets_internal(cs->selector.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& item : cs->items) {
            if (item.match_expr) collect_read_nets_internal(item.match_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            for (const auto& me : item.match_exprs) collect_read_nets_internal(me.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
            for (const auto& s : item.statements) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        }
        return;
    }

    if (auto for_s = dynamic_cast<const ForStatementNode*>(stmt)) {
        collect_stmt_read_nets(for_s->init_stmt.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(for_s->condition.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_stmt_read_nets(for_s->step_stmt.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& s : for_s->body) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto fe = dynamic_cast<const ForeachStatementNode*>(stmt)) {
        size_t raw_nid = engine.get_net_id(scope, fe->array_name);
        if (raw_nid != (size_t)-1) {
            size_t canon = engine.get_canonical_net_id(raw_nid);
            out_net_ids.push_back((uint32_t)canon);
        }
        for (const auto& s : fe->body) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto wh = dynamic_cast<const WhileStatementNode*>(stmt)) {
        collect_read_nets_internal(wh->condition.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& s : wh->body) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto rep = dynamic_cast<const RepeatStatementNode*>(stmt)) {
        collect_read_nets_internal(rep->count_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& s : rep->body) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto fo = dynamic_cast<const ForeverStatementNode*>(stmt)) {
        for (const auto& s : fo->body) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto ba = dynamic_cast<const BlockingAssignNode*>(stmt)) {
        collect_read_nets_internal(ba->rhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (ba->bit_idx) collect_read_nets_internal(ba->bit_idx.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (ba->bit_lsb) collect_read_nets_internal(ba->bit_lsb.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (ba->bit_idx2) collect_read_nets_internal(ba->bit_idx2.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (ba->bit_lsb2) collect_read_nets_internal(ba->bit_lsb2.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(stmt)) {
        collect_read_nets_internal(nba->rhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (nba->bit_idx) collect_read_nets_internal(nba->bit_idx.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (nba->bit_lsb) collect_read_nets_internal(nba->bit_lsb.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (nba->bit_idx2) collect_read_nets_internal(nba->bit_idx2.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (nba->bit_lsb2) collect_read_nets_internal(nba->bit_lsb2.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto mem = dynamic_cast<const MemAssignNode*>(stmt)) {
        collect_read_nets_internal(mem->addr_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        collect_read_nets_internal(mem->rhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto pa = dynamic_cast<const ProceduralAssignNode*>(stmt)) {
        collect_read_nets_internal(pa->rhs.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto ret = dynamic_cast<const ReturnStatementNode*>(stmt)) {
        if (ret->expr) collect_read_nets_internal(ret->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto tc = dynamic_cast<const TaskCallNode*>(stmt)) {
        for (const auto& arg : tc->args) collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto disp = dynamic_cast<const DisplayStatementNode*>(stmt)) {
        for (const auto& arg : disp->arg_exprs) collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sev = dynamic_cast<const SeverityTaskStatementNode*>(stmt)) {
        if (sev->finish_number) collect_read_nets_internal(sev->finish_number.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& arg : sev->arg_exprs) collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto ev_ctl = dynamic_cast<const EventControlStatementNode*>(stmt)) {
        if (!ev_ctl->events.empty()) {
            for (const auto& ev : ev_ctl->events) {
                size_t raw_nid = engine.get_net_id(scope, ev.second);
                if (raw_nid != (size_t)-1) {
                    size_t canon = engine.get_canonical_net_id(raw_nid);
                    out_net_ids.push_back((uint32_t)canon);
                }
            }
        } else {
            size_t raw_nid = engine.get_net_id(scope, ev_ctl->signal_name);
            if (raw_nid != (size_t)-1) {
                size_t canon = engine.get_canonical_net_id(raw_nid);
                out_net_ids.push_back((uint32_t)canon);
            }
        }
        return;
    }

    if (auto wc = dynamic_cast<const WaitConditionStatementNode*>(stmt)) {
        if (wc->condition) collect_read_nets_internal(wc->condition.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (wc->body) collect_stmt_read_nets(wc->body.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto fork_s = dynamic_cast<const ForkStatementNode*>(stmt)) {
        for (const auto& s : fork_s->branches) collect_stmt_read_nets(s.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto delay_s = dynamic_cast<const DelayStatementNode*>(stmt)) {
        if (delay_s->delay_expr) collect_read_nets_internal(delay_s->delay_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto vd = dynamic_cast<const VarDeclStatementNode*>(stmt)) {
        if (vd->init_expr) collect_read_nets_internal(vd->init_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sf = dynamic_cast<const SFormatStatementNode*>(stmt)) {
        if (sf->target_expr) collect_read_nets_internal(sf->target_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (sf->format_expr) collect_read_nets_internal(sf->format_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        for (const auto& arg : sf->arg_exprs) collect_read_nets_internal(arg.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto vc = dynamic_cast<const VoidCastStatementNode*>(stmt)) {
        if (vc->expr) collect_read_nets_internal(vc->expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto sc = dynamic_cast<const SysCastStatementNode*>(stmt)) {
        if (sc->dest_expr) collect_read_nets_internal(sc->dest_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        if (sc->src_expr) collect_read_nets_internal(sc->src_expr.get(), scope, engine, out_net_ids, out_reads_mem, ctx);
        return;
    }

    if (auto r = dynamic_cast<const RandomizeStatementNode*>(stmt)) {
        if (r->call) collect_read_nets(r->call.get(), scope, engine, out_net_ids, out_reads_mem);
        return;
    }
}

static void collect_stmt_write_nets(const StatementNode* stmt, const std::string& scope, const Engine& engine, std::unordered_set<uint32_t>& out_written_nets) {
    if (!stmt) return;

    auto resolve_and_insert = [&](const std::string& raw_name) {
        size_t raw_nid = engine.get_net_id(scope, raw_name);
        if (raw_nid == (size_t)-1) {
            auto dot_pos = raw_name.find('.');
            auto bracket_pos = raw_name.find('[');
            size_t cut = std::min(dot_pos, bracket_pos);
            if (cut != std::string::npos) {
                raw_nid = engine.get_net_id(scope, raw_name.substr(0, cut));
            }
        }
        if (raw_nid != (size_t)-1) {
            size_t canon = engine.get_canonical_net_id(raw_nid);
            out_written_nets.insert((uint32_t)canon);
            const auto& am = engine.get_alias_members();
            if (canon < am.size()) {
                for (size_t aid : am[canon]) {
                    out_written_nets.insert((uint32_t)aid);
                }
            }
            if (raw_nid < am.size()) {
                for (size_t aid : am[raw_nid]) {
                    out_written_nets.insert((uint32_t)aid);
                }
            }
        }
    };

    if (auto ba = dynamic_cast<const BlockingAssignNode*>(stmt)) {
        for (const auto& t : ba->lhs_targets) {
            resolve_and_insert(t);
        }
        return;
    }

    if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(stmt)) {
        resolve_and_insert(nba->target);
        return;
    }

    if (auto pa = dynamic_cast<const ProceduralAssignNode*>(stmt)) {
        resolve_and_insert(pa->target);
        return;
    }

    if (auto blk = dynamic_cast<const BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto if_s = dynamic_cast<const IfStatementNode*>(stmt)) {
        for (const auto& s : if_s->then_branch) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        for (const auto& s : if_s->else_branch) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto cs = dynamic_cast<const CaseStatementNode*>(stmt)) {
        for (const auto& item : cs->items) {
            for (const auto& s : item.statements) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        }
        return;
    }

    if (auto for_s = dynamic_cast<const ForStatementNode*>(stmt)) {
        collect_stmt_write_nets(for_s->init_stmt.get(), scope, engine, out_written_nets);
        collect_stmt_write_nets(for_s->step_stmt.get(), scope, engine, out_written_nets);
        for (const auto& s : for_s->body) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto wh = dynamic_cast<const WhileStatementNode*>(stmt)) {
        for (const auto& s : wh->body) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto rep = dynamic_cast<const RepeatStatementNode*>(stmt)) {
        for (const auto& s : rep->body) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto fo = dynamic_cast<const ForeverStatementNode*>(stmt)) {
        for (const auto& s : fo->body) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }

    if (auto fork_s = dynamic_cast<const ForkStatementNode*>(stmt)) {
        for (const auto& s : fork_s->branches) collect_stmt_write_nets(s.get(), scope, engine, out_written_nets);
        return;
    }
}

static void collect_stmt_read_nets(const StatementNode* stmt, const std::string& scope, const Engine& engine, std::vector<uint32_t>& out_net_ids) {
    bool dummy = false;
    collect_stmt_read_nets(stmt, scope, engine, out_net_ids, dummy);
}

bool Engine::is_excluded_from_net_binding(const std::string& name, const std::string& scope) const {
    if (name.empty() || name[0] == '$') return true;
    if (name.find('.') != std::string::npos || name.find("::") != std::string::npos) return true;

    std::string scoped = scope.empty() ? name : (scope + "." + name);

    // 1. Enum constants
    if (enum_constant_map.find(scoped) != enum_constant_map.end() ||
        enum_constant_map.find(name) != enum_constant_map.end()) {
        return true;
    }

    // 2. Parameters
    if (param_val_map.find(scoped) != param_val_map.end() ||
        param_map.find(scoped) != param_map.end() ||
        param_val_map.find(name) != param_val_map.end() ||
        param_map.find(name) != param_map.end()) {
        return true;
    }

    std::string cur_s = scope;
    while (!cur_s.empty()) {
        std::string s_id = cur_s + "." + name;
        if (param_val_map.find(s_id) != param_val_map.end() ||
            param_map.find(s_id) != param_map.end()) {
            return true;
        }
        auto d = cur_s.rfind('.');
        if (d == std::string::npos) break;
        cur_s = cur_s.substr(0, d);
    }

    for (const auto& pkg : package_defs) {
        if (pkg.second && pkg.second->param_constants.count(name)) {
            return true;
        }
    }

    // 3. Memories
    if (is_memory(scope, name)) return true;

    // 4. Dynamic arrays, queues, associative arrays
    if (is_dynamic_array(name, scope) || is_queue(name, scope) || is_assoc_array(name, scope)) {
        return true;
    }

    // 5. Interface instances
    if (interface_instances.find(scoped) != interface_instances.end() ||
        interface_instances.find(name) != interface_instances.end() ||
        virtual_interface_names.find(name) != virtual_interface_names.end()) {
        return true;
    }

    return false;
}

static void bind_ast_stmt(StatementNode* stmt, const std::string& scope, const Engine& engine);

static void bind_ast_expr(ExpressionNode* expr, const std::string& scope, const Engine& engine) {
    if (!expr) return;

    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (!id->is_bound && !engine.is_excluded_from_net_binding(id->name, scope)) {
            size_t raw_nid = engine.get_net_id(scope, id->name);
            if (raw_nid != (size_t)-1) {
                size_t canon = engine.get_canonical_net_id(raw_nid);
                id->cached_net_id = (uint32_t)canon;
                id->is_bound = true;
            }
        }
        return;
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        if (!idx->is_bound) {
            size_t raw_nid = engine.get_net_id(scope, idx->name);
            if (raw_nid != (size_t)-1) {
                idx->cached_net_id = (uint32_t)engine.get_canonical_net_id(raw_nid);
                idx->is_bound = true;
            }
        }
        if (idx->msb_expr) bind_ast_expr(idx->msb_expr.get(), scope, engine);
        if (idx->lsb_expr) bind_ast_expr(idx->lsb_expr.get(), scope, engine);
        if (idx->bit_msb_expr) bind_ast_expr(idx->bit_msb_expr.get(), scope, engine);
        if (idx->bit_lsb_expr) bind_ast_expr(idx->bit_lsb_expr.get(), scope, engine);
        for (const auto& ex : idx->extra_indices) {
            if (ex) bind_ast_expr(ex.get(), scope, engine);
        }
        return;
    }

    if (auto mem = dynamic_cast<MemberAccessNode*>(expr)) {
        if (!mem->is_bound) {
            std::string full_name = mem->var_name + "." + mem->member_name;
            if (mem->index_expr) {
                if (auto num = dynamic_cast<const NumberNode*>(mem->index_expr.get())) {
                    full_name = mem->var_name + "[" + std::to_string(num->aval) + "]." + mem->member_name;
                }
            }
            size_t raw_nid = engine.get_net_id(scope, full_name);
            if (raw_nid != (size_t)-1) {
                mem->cached_net_id = (uint32_t)engine.get_canonical_net_id(raw_nid);
                mem->is_bound = true;
            }
        }
        if (mem->index_expr) bind_ast_expr(mem->index_expr.get(), scope, engine);
        return;
    }

    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        bind_ast_expr(un->operand.get(), scope, engine);
        return;
    }

    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        bind_ast_expr(bin->lhs.get(), scope, engine);
        bind_ast_expr(bin->rhs.get(), scope, engine);
        return;
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(expr)) {
        bind_ast_expr(tern->condition.get(), scope, engine);
        bind_ast_expr(tern->true_expr.get(), scope, engine);
        bind_ast_expr(tern->false_expr.get(), scope, engine);
        return;
    }

    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        for (const auto& elem : cat->elements) {
            bind_ast_expr(elem.get(), scope, engine);
        }
        return;
    }

    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        for (const auto& elem : ucat->elements) {
            bind_ast_expr(elem.get(), scope, engine);
        }
        return;
    }

    if (auto pm = dynamic_cast<PatternMemberNode*>(expr)) {
        if (pm->value) bind_ast_expr(pm->value.get(), scope, engine);
        return;
    }

    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        bind_ast_expr(rep->count_expr.get(), scope, engine);
        bind_ast_expr(rep->target_expr.get(), scope, engine);
        return;
    }

    if (auto sc = dynamic_cast<StreamingConcatNode*>(expr)) {
        if (sc->slice_size) bind_ast_expr(sc->slice_size.get(), scope, engine);
        for (const auto& elem : sc->stream_items) {
            bind_ast_expr(elem.get(), scope, engine);
        }
        return;
    }

    if (auto fn = dynamic_cast<FunctionCallNode*>(expr)) {
        for (const auto& arg : fn->args) {
            bind_ast_expr(arg.get(), scope, engine);
        }
        return;
    }

    if (auto mc = dynamic_cast<MethodCallNode*>(expr)) {
        for (const auto& arg : mc->args) bind_ast_expr(arg.get(), scope, engine);
        if (mc->with_expr) bind_ast_expr(mc->with_expr.get(), scope, engine);
        return;
    }

    if (auto cast_expr = dynamic_cast<CastNode*>(expr)) {
        bind_ast_expr(cast_expr->expr.get(), scope, engine);
        return;
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(expr)) {
        bind_ast_expr(scast->expr.get(), scope, engine);
        return;
    }

    if (auto sys_cast = dynamic_cast<SysCastCallNode*>(expr)) {
        if (sys_cast->dest_expr) bind_ast_expr(sys_cast->dest_expr.get(), scope, engine);
        if (sys_cast->src_expr) bind_ast_expr(sys_cast->src_expr.get(), scope, engine);
        return;
    }

    if (auto ins = dynamic_cast<InsideNode*>(expr)) {
        if (ins->target) bind_ast_expr(ins->target.get(), scope, engine);
        for (const auto& r : ins->ranges) {
            if (r.low) bind_ast_expr(r.low.get(), scope, engine);
            if (r.high) bind_ast_expr(r.high.get(), scope, engine);
        }
        return;
    }

    if (auto clog = dynamic_cast<Clog2Node*>(expr)) {
        bind_ast_expr(clog->operand.get(), scope, engine);
        return;
    }

    if (auto cb = dynamic_cast<CountBitsNode*>(expr)) {
        if (cb->target_expr) bind_ast_expr(cb->target_expr.get(), scope, engine);
        for (const auto& c : cb->control_bits) {
            bind_ast_expr(c.get(), scope, engine);
        }
        return;
    }

    if (auto vi = dynamic_cast<VectorIntrinsicNode*>(expr)) {
        bind_ast_expr(vi->operand.get(), scope, engine);
        return;
    }

    if (auto sf = dynamic_cast<SFormatfNode*>(expr)) {
        for (const auto& arg : sf->args) {
            bind_ast_expr(arg.get(), scope, engine);
        }
        return;
    }

    if (auto aq = dynamic_cast<ArrayQueryNode*>(expr)) {
        if (aq->array_expr) bind_ast_expr(aq->array_expr.get(), scope, engine);
        return;
    }

    if (auto adq = dynamic_cast<ArrayDimensionQueryNode*>(expr)) {
        if (adq->target) bind_ast_expr(adq->target.get(), scope, engine);
        return;
    }

    if (auto abq = dynamic_cast<ArrayBoundQueryNode*>(expr)) {
        if (abq->target) bind_ast_expr(abq->target.get(), scope, engine);
        if (abq->dimension_expr) bind_ast_expr(abq->dimension_expr.get(), scope, engine);
        return;
    }

    if (auto lc = dynamic_cast<LetCallNode*>(expr)) {
        for (const auto& a : lc->args) bind_ast_expr(a.get(), scope, engine);
        return;
    }
}

static void bind_ast_stmt(StatementNode* stmt, const std::string& scope, const Engine& engine) {
    if (!stmt) return;

    if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
        bind_ast_expr(if_s->condition.get(), scope, engine);
        for (const auto& s : if_s->then_branch) bind_ast_stmt(s.get(), scope, engine);
        for (const auto& s : if_s->else_branch) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto cs = dynamic_cast<CaseStatementNode*>(stmt)) {
        bind_ast_expr(cs->selector.get(), scope, engine);
        for (const auto& item : cs->items) {
            if (item.match_expr) bind_ast_expr(item.match_expr.get(), scope, engine);
            for (const auto& me : item.match_exprs) bind_ast_expr(me.get(), scope, engine);
            for (const auto& s : item.statements) bind_ast_stmt(s.get(), scope, engine);
        }
        return;
    }

    if (auto for_s = dynamic_cast<ForStatementNode*>(stmt)) {
        bind_ast_stmt(for_s->init_stmt.get(), scope, engine);
        bind_ast_expr(for_s->condition.get(), scope, engine);
        bind_ast_stmt(for_s->step_stmt.get(), scope, engine);
        for (const auto& s : for_s->body) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto fe = dynamic_cast<ForeachStatementNode*>(stmt)) {
        for (const auto& s : fe->body) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto wh = dynamic_cast<WhileStatementNode*>(stmt)) {
        bind_ast_expr(wh->condition.get(), scope, engine);
        for (const auto& s : wh->body) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto rep = dynamic_cast<RepeatStatementNode*>(stmt)) {
        bind_ast_expr(rep->count_expr.get(), scope, engine);
        for (const auto& s : rep->body) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto fo = dynamic_cast<ForeverStatementNode*>(stmt)) {
        for (const auto& s : fo->body) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
        bind_ast_expr(ba->rhs.get(), scope, engine);
        if (ba->bit_idx) bind_ast_expr(ba->bit_idx.get(), scope, engine);
        if (ba->bit_lsb) bind_ast_expr(ba->bit_lsb.get(), scope, engine);
        if (ba->bit_idx2) bind_ast_expr(ba->bit_idx2.get(), scope, engine);
        if (ba->bit_lsb2) bind_ast_expr(ba->bit_lsb2.get(), scope, engine);

        if (ba->lhs_targets.size() == 1 && !ba->bit_idx && !ba->stream_lhs && ba->intra_delay == 0) {
            const std::string& tname = ba->lhs_targets[0];
            if (!engine.is_excluded_from_net_binding(tname, scope)) {
                size_t raw_nid = engine.get_net_id(scope, tname);
                if (raw_nid != (size_t)-1) {
                    size_t canon = engine.get_canonical_net_id(raw_nid);
                    ba->cached_net_id = (uint32_t)canon;
                    ba->is_bound = true;
                }
            }
        }
        return;
    }

    if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        bind_ast_expr(nba->rhs.get(), scope, engine);
        if (nba->bit_idx) bind_ast_expr(nba->bit_idx.get(), scope, engine);
        if (nba->bit_lsb) bind_ast_expr(nba->bit_lsb.get(), scope, engine);
        if (nba->bit_idx2) bind_ast_expr(nba->bit_idx2.get(), scope, engine);
        if (nba->bit_lsb2) bind_ast_expr(nba->bit_lsb2.get(), scope, engine);

        if (!nba->bit_idx && !nba->has_intra_event && nba->intra_delay == 0 && !nba->stream_lhs) {
            const std::string& tname = nba->target;
            if (!engine.is_excluded_from_net_binding(tname, scope)) {
                size_t raw_nid = engine.get_net_id(scope, tname);
                if (raw_nid != (size_t)-1) {
                    size_t canon = engine.get_canonical_net_id(raw_nid);
                    nba->cached_net_id = (uint32_t)canon;
                    nba->is_bound = true;
                }
            }
        }
        return;
    }

    if (auto mem = dynamic_cast<MemAssignNode*>(stmt)) {
        bind_ast_expr(mem->addr_expr.get(), scope, engine);
        bind_ast_expr(mem->rhs.get(), scope, engine);
        return;
    }

    if (auto pa = dynamic_cast<ProceduralAssignNode*>(stmt)) {
        bind_ast_expr(pa->rhs.get(), scope, engine);
        return;
    }

    if (auto ret = dynamic_cast<ReturnStatementNode*>(stmt)) {
        if (ret->expr) bind_ast_expr(ret->expr.get(), scope, engine);
        return;
    }

    if (auto tc = dynamic_cast<TaskCallNode*>(stmt)) {
        for (const auto& arg : tc->args) bind_ast_expr(arg.get(), scope, engine);
        return;
    }

    if (auto disp = dynamic_cast<DisplayStatementNode*>(stmt)) {
        for (const auto& arg : disp->arg_exprs) bind_ast_expr(arg.get(), scope, engine);
        return;
    }

    if (auto sev = dynamic_cast<SeverityTaskStatementNode*>(stmt)) {
        if (sev->finish_number) bind_ast_expr(sev->finish_number.get(), scope, engine);
        for (const auto& arg : sev->arg_exprs) bind_ast_expr(arg.get(), scope, engine);
        return;
    }

    if (auto ev_ctl = dynamic_cast<EventControlStatementNode*>(stmt)) {
        for (const auto& idx : ev_ctl->index_exprs) {
            if (idx) bind_ast_expr(idx.get(), scope, engine);
        }
        return;
    }

    if (auto trig = dynamic_cast<EventTriggerStatementNode*>(stmt)) {
        for (const auto& idx : trig->index_exprs) {
            if (idx) bind_ast_expr(idx.get(), scope, engine);
        }
        return;
    }

    if (auto wc = dynamic_cast<WaitConditionStatementNode*>(stmt)) {
        if (wc->condition) bind_ast_expr(wc->condition.get(), scope, engine);
        if (wc->body) bind_ast_stmt(wc->body.get(), scope, engine);
        return;
    }

    if (auto fork_s = dynamic_cast<ForkStatementNode*>(stmt)) {
        for (const auto& s : fork_s->branches) bind_ast_stmt(s.get(), scope, engine);
        return;
    }

    if (auto delay_s = dynamic_cast<DelayStatementNode*>(stmt)) {
        if (delay_s->delay_expr) bind_ast_expr(delay_s->delay_expr.get(), scope, engine);
        return;
    }

    if (auto vd = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        if (vd->init_expr) bind_ast_expr(vd->init_expr.get(), scope, engine);
        return;
    }

    if (auto sf = dynamic_cast<SFormatStatementNode*>(stmt)) {
        if (sf->target_expr) bind_ast_expr(sf->target_expr.get(), scope, engine);
        if (sf->format_expr) bind_ast_expr(sf->format_expr.get(), scope, engine);
        for (const auto& arg : sf->arg_exprs) bind_ast_expr(arg.get(), scope, engine);
        return;
    }

    if (auto vc = dynamic_cast<VoidCastStatementNode*>(stmt)) {
        if (vc->expr) bind_ast_expr(vc->expr.get(), scope, engine);
        return;
    }

    if (auto sc = dynamic_cast<SysCastStatementNode*>(stmt)) {
        if (sc->dest_expr) bind_ast_expr(sc->dest_expr.get(), scope, engine);
        if (sc->src_expr) bind_ast_expr(sc->src_expr.get(), scope, engine);
        return;
    }

    if (auto r = dynamic_cast<RandomizeStatementNode*>(stmt)) {
        if (r->call) bind_ast_expr(r->call.get(), scope, engine);
        return;
    }
}

static bool extract_fast_assignments_from_stmts(const std::vector<std::unique_ptr<StatementNode>>& stmts,
                                                std::vector<FastNetAssign>& out_fast) {
    if (stmts.empty()) return false;
    for (const auto& s_ptr : stmts) {
        StatementNode* s = s_ptr.get();
        if (!s) return false;
        if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
            if (!extract_fast_assignments_from_stmts(blk->statements, out_fast)) {
                return false;
            }
            continue;
        }
        if (auto nba = dynamic_cast<NonBlockingAssignNode*>(s)) {
            if (nba->is_bound && nba->cached_net_id != UINT32_MAX && !nba->bit_idx && !nba->has_intra_event && nba->intra_delay == 0 && !nba->stream_lhs) {
                if (auto rhs_id = dynamic_cast<IdentifierNode*>(nba->rhs.get())) {
                    if (rhs_id->is_bound && rhs_id->cached_net_id != UINT32_MAX) {
                        FastNetAssign fa;
                        fa.dst_net_id = nba->cached_net_id;
                        fa.src_net_id = rhs_id->cached_net_id;
                        fa.is_nba = true;
                        out_fast.push_back(fa);
                        continue;
                    }
                }
            }
            return false;
        }
        if (auto ba = dynamic_cast<BlockingAssignNode*>(s)) {
            if (ba->is_bound && ba->cached_net_id != UINT32_MAX && ba->lhs_targets.size() == 1 && !ba->bit_idx && !ba->stream_lhs && ba->intra_delay == 0) {
                if (auto rhs_id = dynamic_cast<IdentifierNode*>(ba->rhs.get())) {
                    if (rhs_id->is_bound && rhs_id->cached_net_id != UINT32_MAX) {
                        FastNetAssign fa;
                        fa.dst_net_id = ba->cached_net_id;
                        fa.src_net_id = rhs_id->cached_net_id;
                        fa.is_nba = false;
                        out_fast.push_back(fa);
                        continue;
                    }
                }
            }
            return false;
        }
        return false;
    }
    return !out_fast.empty();
}

void Engine::bind_all_ast_nodes() {
    for (auto& rca : resolved_continuous_assigns) {
        for (auto& drv : rca.drivers) {
            if (drv.is_gate) {
                if (drv.gate_idx < gates.size()) {
                    auto& g = gates[drv.gate_idx];
                    for (auto in_expr : g.in_exprs) {
                        bind_ast_expr(in_expr, g.scope, *this);
                    }
                }
            } else if (drv.rhs) {
                bind_ast_expr(drv.rhs, drv.scope, *this);
            }
        }
        if (rca.drivers.size() == 1 && !rca.drivers[0].is_gate && rca.drivers[0].rhs) {
            if (std::getenv("CAS_NO_BYTECODE")) {
                // Pure AST interpreter mode
            } else if (rca.target.net_id < netlist.size() &&
                (netlist[rca.target.net_id].type_name == "real" || netlist[rca.target.net_id].type_name == "shortreal")) {
                // Real targets should be evaluated via evaluator
            } else {
                uint32_t target_w = rca.target.width;
                bool target_s = (rca.target.net_id < netlist.size()) ? netlist[rca.target.net_id].is_signed : false;
                rca.compiled_expr = BytecodeCompiler::compile(rca.drivers[0].rhs, rca.drivers[0].scope, *this, target_w, target_s);
            }
        }
    }

    for (auto& mca : memory_continuous_assigns) {
        if (mca.rhs) bind_ast_expr(mca.rhs.get(), mca.scope, *this);
        if (mca.index_expr) bind_ast_expr(mca.index_expr.get(), mca.scope, *this);
    }

    for (auto& bp : processes) {
        if (!bp.proc) continue;
        for (auto& s : bp.proc->body) {
            bind_ast_stmt(s.get(), bp.scope, *this);
        }

        std::vector<FastNetAssign> fast_list;
        if (!std::getenv("CAS_NO_BYTECODE") && extract_fast_assignments_from_stmts(bp.proc->body, fast_list)) {
            bp.fast_assignments = std::move(fast_list);
            bp.is_pure_fast_proc = true;
        } else if (!std::getenv("CAS_NO_BYTECODE") && (bp.proc->type == ProcessType::COMBINATIONAL || bp.proc->is_always_comb || bp.proc->is_always_latch || bp.proc->type == ProcessType::SEQUENTIAL)) {
            bp.is_bytecode_compiled = BytecodeCompiler::compile_process(bp, *this);
        }
    }

    if (std::getenv("CAS_BYTECODE_STATS")) {
        size_t seq_tot = 0, seq_fast = 0, seq_bc = 0;
        size_t comb_tot = 0, comb_fast = 0, comb_bc = 0;
        for (const auto& bp : processes) {
            if (!bp.proc) continue;
            if (bp.proc->type == ProcessType::SEQUENTIAL) {
                seq_tot++;
                if (bp.is_pure_fast_proc) seq_fast++;
                if (bp.is_bytecode_compiled) seq_bc++;
            } else if (bp.proc->type == ProcessType::COMBINATIONAL || bp.proc->is_always_comb || bp.proc->is_always_latch) {
                comb_tot++;
                if (bp.is_pure_fast_proc) comb_fast++;
                if (bp.is_bytecode_compiled) comb_bc++;
            }
        }
        size_t rca_tot = resolved_continuous_assigns.size(), rca_bc = 0;
        for (const auto& rca : resolved_continuous_assigns) {
            if (rca.compiled_expr.is_compiled) rca_bc++;
        }
        std::cout << "[CAS_BYTECODE_STATS] seq=" << seq_bc << "/" << seq_tot << " (fast=" << seq_fast << ")"
                  << " comb_proc=" << comb_bc << "/" << comb_tot << " (fast=" << comb_fast << ")"
                  << " rca=" << rca_bc << "/" << rca_tot << "\n" << std::flush;

        if (std::getenv("CAS_AUDIT_REMAINING")) {
            auto audit_kind = [&](const char* label, int kind_filter) {
                std::unordered_map<std::string, size_t> pb;
                auto note = [&](std::unordered_set<std::string>& seen, const std::string& k) {
                    if (seen.insert(k).second) pb[k]++;
                };
                std::function<void(ExpressionNode*, const std::string&, std::unordered_set<std::string>&, std::unordered_set<std::string>&)> se;
                std::function<void(StatementNode*, const std::string&, std::unordered_set<std::string>&, std::unordered_set<std::string>&)> ss;
                se = [&](ExpressionNode* e, const std::string& sc, std::unordered_set<std::string>& seen, std::unordered_set<std::string>& locs) {
                    if (!e) return;
                    if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                        if (locs.count(id->name)) return;
                        if (!id->is_bound || id->cached_net_id == UINT32_MAX || id->cached_net_id >= netlist.size()) note(seen, "Expr:UnboundId");
                        return;
                    }
                    if (auto u = dynamic_cast<UnaryOpNode*>(e)) { se(u->operand.get(), sc, seen, locs); return; }
                    if (auto b = dynamic_cast<BinaryOpNode*>(e)) { se(b->lhs.get(), sc, seen, locs); se(b->rhs.get(), sc, seen, locs); return; }
                    if (auto t = dynamic_cast<TernaryOpNode*>(e)) { se(t->condition.get(), sc, seen, locs); se(t->true_expr.get(), sc, seen, locs); se(t->false_expr.get(), sc, seen, locs); return; }
                    if (auto c = dynamic_cast<ConcatNode*>(e)) { if (c->has_select) note(seen, "Expr:ConcatWithSelect"); for (auto& el : c->elements) se(el.get(), sc, seen, locs); return; }
                    if (auto r = dynamic_cast<ReplicateNode*>(e)) { se(r->target_expr.get(), sc, seen, locs); return; }
                    if (auto s = dynamic_cast<StaticCastExprNode*>(e)) { se(s->expr.get(), sc, seen, locs); return; }
                    if (auto c = dynamic_cast<CastNode*>(e)) { se(c->expr.get(), sc, seen, locs); return; }
                    if (auto idx = dynamic_cast<IndexSelectNode*>(e)) {
                        if (!idx->extra_indices.empty()) note(seen, "Expr:MultiDimIndexSelect");
                        else if (idx->has_bit_select) note(seen, "Expr:IndexPlusBitSelect");
                        else if (idx->is_part_select && !idx->is_plus_colon && !idx->is_minus_colon && idx->msb_expr && !dynamic_cast<NumberNode*>(idx->msb_expr.get())) note(seen, "Expr:DynRangePartSelect");
                        se(idx->index_expr.get(), sc, seen, locs); se(idx->msb_expr.get(), sc, seen, locs); se(idx->lsb_expr.get(), sc, seen, locs);
                        return;
                    }
                    if (auto m = dynamic_cast<MemberAccessNode*>(e)) { se(m->index_expr.get(), sc, seen, locs); return; }
                    if (dynamic_cast<FunctionCallNode*>(e)) { note(seen, "Expr:FunctionCall"); return; }
                    if (dynamic_cast<MethodCallNode*>(e)) { note(seen, "Expr:MethodCall"); return; }
                    if (dynamic_cast<UnpackedConcatNode*>(e)) { note(seen, "Expr:UnpackedConcat"); return; }
                    if (dynamic_cast<NumberNode*>(e)) return;
                    note(seen, "Expr:Other");
                };
                ss = [&](StatementNode* s, const std::string& sc, std::unordered_set<std::string>& seen, std::unordered_set<std::string>& locs) {
                    if (!s) return;
                    if (auto blk = dynamic_cast<BlockStatementNode*>(s)) { for (auto& x : blk->statements) ss(x.get(), sc, seen, locs); return; }
                    if (auto ma = dynamic_cast<MemAssignNode*>(s)) {
                        std::string sm = sc.empty() ? ma->mem_name : (sc + "." + ma->mem_name);
                        bool in_mem = memory_map.count(sm) || memory_map.count(ma->mem_name);
                        if (!in_mem) note(seen, ma->member_name.empty() ? "MemAssign:PackedNet" : "MemAssign:PackedNetWithMember");
                        else if (!ma->member_name.empty()) note(seen, "MemAssign:UnpackedMemWithMember");
                        else note(seen, "MemAssign:UnpackedMemOther");
                        se(ma->addr_expr.get(), sc, seen, locs);
                        se(ma->rhs.get(), sc, seen, locs);
                        return;
                    }
                    if (auto ba = dynamic_cast<BlockingAssignNode*>(s)) {
                        if (!ba->extra_indices.empty() || ba->bit_idx2 || ba->bit_lsb2) note(seen, "BA:MultiDimOr2ndSlice");
                        else if (ba->op != "=") note(seen, "BA:CompoundOp");
                        else if (ba->lhs_targets.size() > 1) note(seen, "BA:MultiTargetConcat");
                        else if (!ba->is_bound && ba->lhs_targets.size() == 1 && !locs.count(ba->lhs_targets[0])) note(seen, "BA:UnboundTarget");
                        se(ba->rhs.get(), sc, seen, locs);
                        return;
                    }
                    if (auto nba = dynamic_cast<NonBlockingAssignNode*>(s)) {
                        if (!nba->extra_indices.empty() || nba->bit_idx2 || nba->bit_lsb2) note(seen, "NBA:MultiDimOr2ndSlice");
                        else if (nba->lhs_targets.size() > 1) note(seen, "NBA:MultiTargetConcat");
                        else if (!nba->is_bound) note(seen, "NBA:UnboundTarget");
                        se(nba->rhs.get(), sc, seen, locs);
                        return;
                    }
                    if (auto ifs = dynamic_cast<IfStatementNode*>(s)) {
                        se(ifs->condition.get(), sc, seen, locs);
                        for (auto& x : ifs->then_branch) ss(x.get(), sc, seen, locs);
                        for (auto& x : ifs->else_branch) ss(x.get(), sc, seen, locs);
                        return;
                    }
                    if (auto cs = dynamic_cast<CaseStatementNode*>(s)) {
                        se(cs->selector.get(), sc, seen, locs);
                        for (auto& it : cs->items) {
                            if (it.match_expr) se(it.match_expr.get(), sc, seen, locs);
                            for (auto& me : it.match_exprs) se(me.get(), sc, seen, locs);
                            for (auto& x : it.statements) ss(x.get(), sc, seen, locs);
                        }
                        return;
                    }
                    if (auto vd = dynamic_cast<VarDeclStatementNode*>(s)) { locs.insert(vd->var_name); se(vd->init_expr.get(), sc, seen, locs); return; }
                    if (auto fl = dynamic_cast<ForStatementNode*>(s)) {
                        ss(fl->init_stmt.get(), sc, seen, locs);
                        se(fl->condition.get(), sc, seen, locs);
                        ss(fl->step_stmt.get(), sc, seen, locs);
                        for (auto& x : fl->body) ss(x.get(), sc, seen, locs);
                        return;
                    }
                    if (dynamic_cast<ForeachStatementNode*>(s)) { note(seen, "Stmt:Foreach"); return; }
                    if (dynamic_cast<TaskCallNode*>(s)) { note(seen, "Stmt:TaskCall"); return; }
                    note(seen, "Stmt:Other");
                };
                for (const auto& bp : processes) {
                    if (!bp.proc || bp.is_pure_fast_proc || bp.is_bytecode_compiled) continue;
                    bool is_seq = (bp.proc->type == ProcessType::SEQUENTIAL);
                    bool is_comb = (bp.proc->type == ProcessType::COMBINATIONAL || bp.proc->is_always_comb || bp.proc->is_always_latch);
                    if ((kind_filter == 0 && !is_seq) || (kind_filter == 1 && !is_comb)) continue;
                    std::unordered_set<std::string> seen, locs;
                    for (auto& x : bp.proc->body) ss(x.get(), bp.scope, seen, locs);
                }
                std::vector<std::pair<std::string, size_t>> v(pb.begin(), pb.end());
                std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
                std::cout << "[AUDIT_" << label << "]\n";
                for (size_t i = 0; i < v.size() && i < 15; ++i) {
                    std::cout << "  " << v[i].first << " : " << v[i].second << "\n";
                }
            };
            audit_kind("SEQ_REMAINING", 0);
            audit_kind("COMB_REMAINING", 1);

            std::unordered_map<std::string, size_t> rca_pb;
            size_t rca_2s_64 = 0, rca_4s_64 = 0, rca_wide = 0, rca_uncomp = 0;
            for (const auto& rca : resolved_continuous_assigns) {
                if (rca.compiled_expr.is_compiled) {
                    if (rca.target.width > 64) rca_wide++;
                    else if (!rca.compiled_expr.is_pure_2state_64) rca_4s_64++;
                    else rca_2s_64++;
                } else {
                    rca_uncomp++;
                    if (rca.drivers.size() > 1) rca_pb["RCA:MultiDriver"]++;
                    else if (rca.drivers.empty()) rca_pb["RCA:EmptyDrivers"]++;
                    else if (rca.drivers[0].is_gate) rca_pb["RCA:Gate"]++;
                    else if (rca.target.width > 64) rca_pb["RCA:WideTarget>64"]++;
                    else if (rca.drivers[0].rhs) {
                        std::unordered_set<std::string> seen, locs;
                        std::function<void(ExpressionNode*)> chk = [&](ExpressionNode* e) {
                            if (!e) return;
                            if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                                if (!id->is_bound && get_net_id(rca.drivers[0].scope, id->name) == (size_t)-1) {
                                    seen.insert("Expr:UnboundId");
                                }
                                return;
                            }
                            if (dynamic_cast<FunctionCallNode*>(e)) { seen.insert("Expr:FunctionCall"); return; }
                            if (dynamic_cast<UnpackedConcatNode*>(e)) { seen.insert("Expr:UnpackedConcat"); return; }
                            if (auto idx = dynamic_cast<IndexSelectNode*>(e)) {
                                if (idx->bit_msb_expr || idx->bit_lsb_expr || !idx->extra_indices.empty()) seen.insert("Expr:IndexPlusBitSelect");
                                else if (idx->msb_expr && idx->lsb_expr) seen.insert("Expr:DynRangePartSelect");
                                chk(idx->index_expr.get()); chk(idx->msb_expr.get()); chk(idx->lsb_expr.get());
                                return;
                            }
                            if (auto ma = dynamic_cast<MemberAccessNode*>(e)) {
                                if (ma->index_expr) seen.insert("Expr:MemberWithIndex");
                                else if (ma->has_member_select) seen.insert("Expr:MemberWithSelect");
                                else seen.insert("Expr:MemberAccess");
                                if (ma->index_expr) chk(ma->index_expr.get());
                                return;
                            }
                            if (auto c = dynamic_cast<CastNode*>(e)) { seen.insert("Expr:Cast"); chk(c->expr.get()); return; }
                            if (auto n = dynamic_cast<NumberNode*>(e)) { if (n->is_real) seen.insert("Expr:RealNum"); return; }
                            if (auto b = dynamic_cast<BinaryOpNode*>(e)) { chk(b->lhs.get()); chk(b->rhs.get()); return; }
                            if (auto u = dynamic_cast<UnaryOpNode*>(e)) { chk(u->operand.get()); return; }
                            if (auto t = dynamic_cast<TernaryOpNode*>(e)) { chk(t->condition.get()); chk(t->true_expr.get()); chk(t->false_expr.get()); return; }
                            if (auto c = dynamic_cast<ConcatNode*>(e)) { for (auto& x : c->elements) chk(x.get()); return; }
                            if (auto r = dynamic_cast<ReplicateNode*>(e)) { chk(r->count_expr.get()); chk(r->target_expr.get()); return; }
                            seen.insert(std::string("ExprNode:") + typeid(*e).name());
                        };
                        chk(rca.drivers[0].rhs);
                        if (seen.empty()) seen.insert("RCA:Other");
                        for (const auto& k : seen) rca_pb[k]++;
                    }
                }
            }
            std::cout << "[AUDIT_RCA_SUMMARY] 2s_64=" << rca_2s_64 << " 4s_64=" << rca_4s_64
                      << " wide>64=" << rca_wide << " uncomp=" << rca_uncomp << "\n";
            std::vector<std::pair<std::string, size_t>> rv(rca_pb.begin(), rca_pb.end());
            std::sort(rv.begin(), rv.end(), [](auto& a, auto& b) { return a.second > b.second; });
            std::cout << "[AUDIT_RCA_REMAINING]\n";
            for (size_t i = 0; i < rv.size() && i < 10; ++i) {
                std::cout << "  " << rv[i].first << " : " << rv[i].second << "\n";
            }
        }
    }

    topological_order = DependencyGraph::build_and_sort_rcas(resolved_continuous_assigns, *this, elab_log_out);

    bool do_native_codegen = !std::getenv("CAS_NO_NATIVE") &&
                             (enable_native_codegen || (std::getenv("CAS_NATIVE_CODEGEN") != nullptr) || (netlist.size() >= 100));
    if (do_native_codegen) {
        std::string out_path = native_codegen_output_path;
        if (const char* env_path = std::getenv("CAS_NATIVE_CODEGEN_PATH")) {
            out_path = env_path;
        } else {
#ifndef _WIN32
            out_path = "/tmp/cas_native_comb_" + std::to_string(getpid()) + ".cpp";
#endif
        }
        bool gen_ok = NativeCodeGen::generate_comb_source(out_path, resolved_continuous_assigns, processes, *this);
        if (gen_ok) {
            std::string so_path = "/tmp/cas_native_comb.so";
#ifdef _WIN32
            so_path = "cas_native_comb.so";
#endif
            if (const char* env_so = std::getenv("CAS_NATIVE_SO_PATH")) {
                so_path = env_so;
            }
            bool jit_ok = NativeJIT::compile_and_load(out_path, so_path, scheduler.native_dispatch);
            if (jit_ok) {
                size_t active_rcas = 0;
                for (size_t i = 0; i < scheduler.native_dispatch.rca_count; ++i) {
                    if (scheduler.native_dispatch.rca_table[i] != nullptr) active_rcas++;
                }
                size_t active_procs = 0;
                for (size_t i = 0; i < scheduler.native_dispatch.proc_count; ++i) {
                    if (scheduler.native_dispatch.proc_table[i] != nullptr) active_procs++;
                }
                size_t native_seq_count = 0;
                for (const auto& bp : processes) {
                    if (bp.is_native_seq || bp.is_native_seq_ext) native_seq_count++;
                }
                size_t ast_rcas = 0;
                for (size_t i = 0; i < scheduler.native_dispatch.ast_rca_count; ++i) {
                    if (scheduler.native_dispatch.ast_rca_table[i] != nullptr) ast_rcas++;
                }
                size_t ast_procs = 0;
                for (size_t i = 0; i < scheduler.native_dispatch.ast_proc_count; ++i) {
                    if (scheduler.native_dispatch.ast_proc_table[i] != nullptr) ast_procs++;
                }
                std::cout << "[Native JIT] Successfully compiled and dynamically linked "
                          << active_rcas << " RCAs (" << (scheduler.native_dispatch.topological_comb_fn ? "Topologically Flattened" : "Individual") << "), "
                          << active_procs << " Comb Procs, " << native_seq_count << " Seq Procs, "
                          << ast_rcas << " AST-Native RCAs, and " << ast_procs << " AST-Native Procs into execution kernel.\n";
            } else {
                std::cout << "[Native JIT] Warning: compile_and_load failed, falling back to bytecode engine.\n";
            }

            if (!scheduler.native_dispatch.is_active && std::getenv("CAS_ENABLE_TOPO") && LlvmJIT::is_available()) {
                bool llvm_ok = LlvmJIT::compile_and_bind(resolved_continuous_assigns, processes, *this, scheduler.llvm_dispatch);
                if (llvm_ok) {
                    std::cout << "[LLVM ORC JIT] In-memory JIT execution kernel bound to StratifiedScheduler.\n";
                }
            }
        } else {
            std::cout << "[NativeCodeGen] Failed to generate " << out_path << "\n";
        }
    }
}

void Engine::build_fanout_graph() {
    fanout.resize(netlist.size());
    fanout.mem_reading_rcas.clear();
    fanout.mem_reading_comb_procs.clear();
    fanout.mem_reading_mcas.clear();

    // 1. Build net_to_rca
    for (size_t rca_idx = 0; rca_idx < resolved_continuous_assigns.size(); ++rca_idx) {
        const auto& rca = resolved_continuous_assigns[rca_idx];
        std::vector<uint32_t> read_nets;
        std::vector<std::string> read_mems;
        bool reads_mem = false;
        FuncSensContext rca_ctx;
        rca_ctx.read_mems = &read_mems;
        if (rca.compiled_expr.is_compiled) {
            for (const auto& inst : rca.compiled_expr.instructions) {
                if (inst.op == Opcode::DONE) break;
                if (inst.op == Opcode::PUSH_NET_U64 || inst.op == Opcode::PUSH_NET_VAL) {
                    read_nets.push_back((uint32_t)get_canonical_net_id(inst.arg0));
                } else if (inst.op == Opcode::LOAD_MEM_WORD && inst.arg0 < rca.compiled_expr.mem_table.size()) {
                    reads_mem = true;
                    read_mems.push_back(rca.compiled_expr.mem_table[inst.arg0].scoped_name);
                }
            }
        } else {
            for (const auto& drv : rca.drivers) {
                if (drv.is_gate) {
                    if (drv.gate_idx < gates.size()) {
                        const auto& g = gates[drv.gate_idx];
                        for (auto in_expr : g.in_exprs) {
                            collect_read_nets_internal(in_expr, g.scope, *this, read_nets, reads_mem, &rca_ctx);
                        }
                    }
                } else if (drv.rhs) {
                    collect_read_nets_internal(drv.rhs, drv.scope, *this, read_nets, reads_mem, &rca_ctx);
                }
            }
        }
        std::sort(read_nets.begin(), read_nets.end());
        read_nets.erase(std::unique(read_nets.begin(), read_nets.end()), read_nets.end());

        if (reads_mem) {
            fanout.mem_reading_rcas.push_back((uint32_t)rca_idx);
            std::sort(read_mems.begin(), read_mems.end());
            read_mems.erase(std::unique(read_mems.begin(), read_mems.end()), read_mems.end());
            for (const auto& mname : read_mems) {
                fanout.mem_to_rca[mname].push_back((uint32_t)rca_idx);
            }
        }

        for (uint32_t nid : read_nets) {
            if (nid < fanout.net_to_rca.size()) {
                fanout.net_to_rca[nid].push_back((uint32_t)rca_idx);
            }
        }
    }

    // 2. Build net_to_comb_proc
    for (size_t pid = 0; pid < processes.size(); ++pid) {
        auto& bp = processes[pid];
        if (!bp.proc) continue;
        if (bp.proc->type != ProcessType::COMBINATIONAL && !bp.proc->is_always_comb && !bp.proc->is_always_latch) continue;

        std::vector<uint32_t> read_nets;
        std::vector<std::string> read_mems;
        bool reads_mem = false;
        for (const auto& sens : bp.proc->sensitivity_list) {
            size_t raw_nid = get_net_id(bp.scope, sens.signal_name);
            if (raw_nid != (size_t)-1) {
                size_t canon = get_canonical_net_id(raw_nid);
                read_nets.push_back((uint32_t)canon);
            }
        }
        std::unordered_set<uint32_t> written_nets;
        FuncSensContext sens_ctx;
        sens_ctx.read_mems = &read_mems;
        for (const auto& s : bp.proc->body) {
            collect_stmt_read_nets(s.get(), bp.scope, *this, read_nets, reads_mem, &sens_ctx);
            collect_stmt_write_nets(s.get(), bp.scope, *this, written_nets);
        }
        for (uint32_t tid : bp.comb_target_nets) {
            written_nets.insert((uint32_t)get_canonical_net_id(tid));
            if (tid < alias_members.size()) {
                for (size_t aid : alias_members[tid]) {
                    written_nets.insert((uint32_t)aid);
                }
            }
        }
        bp.comb_written_nets.assign(written_nets.begin(), written_nets.end());
        std::sort(read_nets.begin(), read_nets.end());
        read_nets.erase(std::unique(read_nets.begin(), read_nets.end()), read_nets.end());

        if (reads_mem) {
            fanout.mem_reading_comb_procs.push_back((uint32_t)pid);
            std::sort(read_mems.begin(), read_mems.end());
            read_mems.erase(std::unique(read_mems.begin(), read_mems.end()), read_mems.end());
            for (const auto& mname : read_mems) {
                fanout.mem_to_comb_proc[mname].push_back((uint32_t)pid);
            }
        }

        for (uint32_t nid : read_nets) {
            // IEEE 1800-2023 9.2.2.2: Do not sensitize process to its own written targets
            if (written_nets.count(nid)) continue;
            if (nid < fanout.net_to_comb_proc.size()) {
                fanout.net_to_comb_proc[nid].push_back((uint32_t)pid);
            }
        }
    }

    // 3. Build net_to_mca
    for (size_t mca_idx = 0; mca_idx < memory_continuous_assigns.size(); ++mca_idx) {
        const auto& mca = memory_continuous_assigns[mca_idx];
        std::vector<uint32_t> read_nets;
        std::vector<std::string> read_mems;
        bool reads_mem = false;
        FuncSensContext mca_ctx;
        mca_ctx.read_mems = &read_mems;
        if (mca.rhs) collect_read_nets_internal(mca.rhs.get(), mca.scope, *this, read_nets, reads_mem, &mca_ctx);
        if (mca.index_expr) collect_read_nets_internal(mca.index_expr.get(), mca.scope, *this, read_nets, reads_mem, &mca_ctx);
        if (reads_mem) {
            fanout.mem_reading_mcas.push_back((uint32_t)mca_idx);
            std::sort(read_mems.begin(), read_mems.end());
            read_mems.erase(std::unique(read_mems.begin(), read_mems.end()), read_mems.end());
            for (const auto& mname : read_mems) {
                fanout.mem_to_mca[mname].push_back((uint32_t)mca_idx);
            }
        }
        std::sort(read_nets.begin(), read_nets.end());
        read_nets.erase(std::unique(read_nets.begin(), read_nets.end()), read_nets.end());

        for (uint32_t nid : read_nets) {
            if (nid < fanout.net_to_mca.size()) {
                fanout.net_to_mca[nid].push_back((uint32_t)mca_idx);
            }
        }
    }

    // 4. Mirror fanout to alias members
    for (size_t canon_nid = 0; canon_nid < alias_members.size(); ++canon_nid) {
        if (!alias_members[canon_nid].empty()) {
            for (size_t other_id : alias_members[canon_nid]) {
                if (other_id != canon_nid && other_id < fanout.net_to_rca.size()) {
                    fanout.net_to_rca[other_id] = fanout.net_to_rca[canon_nid];
                    fanout.net_to_comb_proc[other_id] = fanout.net_to_comb_proc[canon_nid];
                    if (other_id < fanout.net_to_mca.size()) {
                        fanout.net_to_mca[other_id] = fanout.net_to_mca[canon_nid];
                    }
                }
            }
        }
    }
}

