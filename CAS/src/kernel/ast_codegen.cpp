#include "../../include/kernel/ast_codegen.hpp"
#include "../../include/kernel/codegen.hpp"
#include "../../include/kernel/bytecode.hpp"
#include "../../include/engine.hpp"
#include "../../include/frontend/ast_expr.hpp"
#include "../../include/frontend/ast_stmt.hpp"
#include <sstream>
#include <iomanip>
#include <unordered_map>

struct AstLocalVar {
    std::string cname;
    uint32_t width = 32;
    bool is_signed = false;
    std::string type_name;
};

struct AstNativeCodeGen::LowerCtx {
    Engine& engine;
    std::string scope;
    std::vector<void*>& out_exprs;
    std::vector<void*>& out_stmts;
    std::vector<std::string>& out_scopes;
    std::unordered_map<std::string, AstLocalVar> locals;
    std::unordered_map<std::string, int64_t> const_locals;
    std::vector<uint32_t> read_nids;
    std::vector<uint32_t> write_nids;
    bool for_fixpoint = false;
    bool has_unlowered_stmt = false;
    bool has_mem_writes = false;
    uint32_t next_loc_id = 0;
    const BoundProcess* bp = nullptr;
    std::string pkg_prefix;
    uint32_t func_depth = 0;
    bool in_func = false;
    uint32_t func_ret_w = 0;
    bool in_cpp_loop = false;

    uint32_t reg_expr(ExpressionNode* e) {
        if (static const char* why_env = std::getenv("CAS_AUDIT_FALLBACK_WHY"); why_env && e) {
            if (why_env[0] == '2' ||
                scope.find("icache") != std::string::npos || scope.find("store_buffer") != std::string::npos ||
                scope.find("arbiter") != std::string::npos || scope.find("pmp") != std::string::npos) {
                fprintf(stderr, "[FB_EXPR] scope=%s type=%s\n", scope.c_str(), typeid(*e).name());
            }
        }
        uint32_t idx = static_cast<uint32_t>(out_exprs.size());
        out_exprs.push_back(static_cast<void*>(e));
        return idx;
    }
    uint32_t reg_stmt(StatementNode* s) {
        if (static const char* why_env = std::getenv("CAS_AUDIT_FALLBACK_WHY"); why_env && s) {
            if (why_env[0] == '2' ||
                scope.find("sclt") != std::string::npos || scope.find("perf_counters") != std::string::npos ||
                scope.find("cva6_rvfi") != std::string::npos || scope.find("csr_regfile") != std::string::npos ||
                scope.find("scoreboard") != std::string::npos || scope.find("tc_sram") != std::string::npos ||
                scope.find("hpdcache_mshr") != std::string::npos) {
                fprintf(stderr, "[FB_STMT] scope=%s type=%s\n", scope.c_str(), typeid(*s).name());
            }
        }
        uint32_t idx = static_cast<uint32_t>(out_stmts.size());
        out_stmts.push_back(static_cast<void*>(s));
        return idx;
    }
    uint32_t reg_scope(const std::string& sc) {
        uint32_t idx = static_cast<uint32_t>(out_scopes.size());
        out_scopes.push_back(sc);
        return idx;
    }
    uint32_t reg_mem(MemoryArray* m, const std::string& scoped_name) {
        auto& mems = engine.scheduler.native_dispatch.ast_mems;
        auto& names = engine.scheduler.native_dispatch.ast_mem_names;
        uint32_t idx = static_cast<uint32_t>(mems.size());
        mems.push_back(static_cast<void*>(m));
        names.push_back(scoped_name);
        return idx;
    }
};

MemoryArray* AstNativeCodeGen::resolve_memory_ptr(Engine& engine, const std::string& scope, const std::string& name, std::string& out_scoped) {
    if (engine.get_queue(name, scope) || engine.get_dynamic_array(name, scope) || engine.get_assoc_array(name, scope)) {
        return nullptr;
    }
    std::string scoped_mem = scope.empty() ? name : (scope + "." + name);
    if (engine.memory_map.find(scoped_mem) == engine.memory_map.end() &&
        engine.net_map.find(scoped_mem) == engine.net_map.end()) {
        std::string cur_s = scope;
        while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + name) == engine.memory_map.end()) {
            auto dot = cur_s.rfind('.');
            cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
        }
        if (!cur_s.empty()) scoped_mem = cur_s + "." + name;
        else if (engine.memory_map.find(name) != engine.memory_map.end()) scoped_mem = name;
    }
    auto mit = engine.memory_map.find(scoped_mem);
    if (mit == engine.memory_map.end()) return nullptr;
    out_scoped = scoped_mem;
    return &mit->second;
}

static std::string mask_str(uint32_t w) {
    if (w == 0) return "0ULL";
    if (w >= 64) return "~0ULL";
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << ((1ULL << w) - 1ULL) << "ULL";
    return oss.str();
}

static std::string u64_lit(uint64_t v) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << v << "ULL";
    return oss.str();
}

bool AstNativeCodeGen::lookup_const_u64(const Engine& engine, const std::string& scope, const std::string& name, uint64_t& out_v, uint32_t& out_w, bool& out_s) {
    LogicVal cv;
    if (BytecodeCompiler::lookup_const_val(engine, scope, name, cv, true) &&
        !cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
        cv.width > 0 && cv.width <= 64) {
        out_v = cv.aval;
        out_w = cv.width;
        out_s = cv.is_signed;
        return true;
    }
    return false;
}

bool AstNativeCodeGen::eval_const_i64(ExpressionNode* expr, Engine& engine, const std::string& scope, int64_t& out, const LowerCtx* ctx) {
    if (!expr) return false;
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        if (num->is_real || num->bval != 0 || !num->wide_aval.empty()) return false;
        uint64_t v = num->aval;
        if (num->is_signed && num->width > 0 && num->width < 64 && ((v >> (num->width - 1)) & 1ULL)) {
            v |= (~0ULL << num->width);
        }
        out = static_cast<int64_t>(v);
        return true;
    }
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (ctx) {
            if (ctx->locals.count(id->name)) return false;
            auto clit = ctx->const_locals.find(id->name);
            if (clit != ctx->const_locals.end()) {
                out = clit->second;
                return true;
            }
        }
        uint64_t v = 0; uint32_t w = 0; bool s = false;
        if (lookup_const_u64(engine, scope, id->name, v, w, s)) {
            if (s && w > 0 && w < 64 && ((v >> (w - 1)) & 1ULL)) v |= (~0ULL << w);
            out = static_cast<int64_t>(v);
            return true;
        }
        return false;
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        if (!cat->has_select && cat->elements.size() == 1) {
            return eval_const_i64(cat->elements[0].get(), engine, scope, out, ctx);
        }
        return false;
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        if (ctx && ctx->locals.count(ma->var_name)) return false;
        LogicVal dummy_cv;
        if (!ma->index_expr && !ma->has_member_select && engine.get_net_id(scope, ma->var_name) == (size_t)-1 &&
            BytecodeCompiler::lookup_const_val(engine, scope, ma->var_name, dummy_cv, true)) {
            LogicVal cv = engine.evaluator.get_expr_eval().eval(ma, scope);
            if (!cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
                cv.width > 0 && cv.width <= 64) {
                uint64_t v = cv.aval;
                if (cv.is_signed && cv.width < 64 && ((v >> (cv.width - 1)) & 1ULL)) v |= (~0ULL << cv.width);
                out = static_cast<int64_t>(v);
                return true;
            }
        }
        return false;
    }
    if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
        if ((fc->func_name == "$unsigned" || fc->func_name == "$signed") && fc->args.size() == 1) {
            return eval_const_i64(fc->args[0].get(), engine, scope, out, ctx);
        }
        if (fc->func_name == "$clog2" && fc->args.size() == 1) {
            int64_t av = 0;
            if (eval_const_i64(fc->args[0].get(), engine, scope, av, ctx) && av >= 0) {
                uint64_t uv = static_cast<uint64_t>(av);
                int64_t res = 0;
                if (uv > 1ULL) {
                    uint64_t t = uv - 1ULL;
                    while (t > 0ULL) { ++res; t >>= 1U; }
                }
                out = res;
                return true;
            }
        }
        if (fc->func_name == "$bits" || fc->func_name == "$clog2") {
            LogicVal cv = engine.evaluator.get_expr_eval().eval(fc, scope);
            if (!cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
                cv.width > 0 && cv.width <= 64) {
                uint64_t v = cv.aval;
                if (cv.is_signed && cv.width < 64 && ((v >> (cv.width - 1)) & 1ULL)) v |= (~0ULL << cv.width);
                out = static_cast<int64_t>(v);
                return true;
            }
        }
        return false;
    }
    if (auto sc = dynamic_cast<StaticCastExprNode*>(expr)) {
        if (sc->kind == CastKind::UNSIGNED || sc->kind == CastKind::SIGNED) {
            return eval_const_i64(sc->expr.get(), engine, scope, out, ctx);
        }
        return false;
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        int64_t v = 0;
        if (!eval_const_i64(un->operand.get(), engine, scope, v, ctx)) return false;
        if (un->op == "-") { out = -v; return true; }
        if (un->op == "~") { out = ~v; return true; }
        if (un->op == "!") { out = (v == 0) ? 1 : 0; return true; }
        return false;
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        int64_t l = 0, r = 0;
        if (!eval_const_i64(bin->lhs.get(), engine, scope, l, ctx) ||
            !eval_const_i64(bin->rhs.get(), engine, scope, r, ctx)) return false;
        if (bin->op == "+") { out = l + r; return true; }
        if (bin->op == "-") { out = l - r; return true; }
        if (bin->op == "*") { out = l * r; return true; }
        if (bin->op == "/" && r != 0) { out = l / r; return true; }
        if (bin->op == "%" && r != 0) { out = l % r; return true; }
        if (bin->op == "<<") { out = (r >= 0 && r < 64) ? (l << r) : 0; return true; }
        if (bin->op == ">>") { out = (r >= 0 && r < 64) ? (int64_t)((uint64_t)l >> r) : 0; return true; }
        if (bin->op == "&") { out = l & r; return true; }
        if (bin->op == "|") { out = l | r; return true; }
        if (bin->op == "^") { out = l ^ r; return true; }
        if (bin->op == "**" && r >= 0 && r < 63) {
            int64_t p = 1;
            for (int64_t k = 0; k < r; ++k) p *= l;
            out = p;
            return true;
        }
        return false;
    }
    return false;
}

const PackedStructType* AstNativeCodeGen::find_struct(const Engine& engine, const std::string& scope, const std::string& tname) {
    if (tname.empty()) return nullptr;
    auto lookup_one = [&](const std::string& tn) -> const PackedStructType* {
        if (!scope.empty()) {
            std::string cur = scope;
            while (!cur.empty()) {
                auto it = engine.struct_types.find(cur + "." + tn);
                if (it != engine.struct_types.end()) return &it->second;
                auto dot = cur.rfind('.');
                if (dot == std::string::npos) break;
                cur = cur.substr(0, dot);
            }
        }
        auto it = engine.struct_types.find(tn);
        return (it != engine.struct_types.end()) ? &it->second : nullptr;
    };
    if (const PackedStructType* st = lookup_one(tname)) return st;
    auto col = tname.rfind("::");
    if (col != std::string::npos) {
        std::string dotted = tname;
        size_t pos = 0;
        while ((pos = dotted.find("::", pos)) != std::string::npos) {
            dotted.replace(pos, 2, ".");
            pos += 1;
        }
        if (const PackedStructType* st = lookup_one(dotted)) return st;
        if (const PackedStructType* st = lookup_one(tname.substr(col + 2))) return st;
    } else {
        std::string dot_sfx = "." + tname;
        std::string col_sfx = "::" + tname;
        const PackedStructType* found = nullptr;
        for (const auto& kv : engine.struct_types) {
            if ((kv.first.size() > dot_sfx.size() && kv.first.compare(kv.first.size() - dot_sfx.size(), dot_sfx.size(), dot_sfx) == 0) ||
                (kv.first.size() > col_sfx.size() && kv.first.compare(kv.first.size() - col_sfx.size(), col_sfx.size(), col_sfx) == 0)) {
                if (found && found->total_width != kv.second.total_width) { found = nullptr; break; }
                found = &kv.second;
            }
        }
        if (found) return found;
    }
    return nullptr;
}

const VariableDimMetadata* AstNativeCodeGen::find_vdm(const Engine& engine, const std::string& scope, const std::string& name) {
    if (!scope.empty()) {
        std::string cur = scope;
        while (!cur.empty()) {
            auto it = engine.var_dimensions.find(cur + "." + name);
            if (it != engine.var_dimensions.end()) return &it->second;
            auto dot = cur.rfind('.');
            if (dot == std::string::npos) break;
            cur = cur.substr(0, dot);
        }
    }
    auto it = engine.var_dimensions.find(name);
    return (it != engine.var_dimensions.end()) ? &it->second : nullptr;
}

bool AstNativeCodeGen::resolve_nested_member(
    const Engine& engine, const std::string& scope,
    const PackedStructType* st, const std::string& member_path,
    uint32_t& out_off, uint32_t& out_w, bool& out_s,
    std::string* out_leaf_type, const StructMember** out_leaf_sm
) {
    if (!st || member_path.empty()) return false;
    const PackedStructType* cur_st = st;
    std::string rem = member_path;
    uint32_t acc = 0;
    while (!rem.empty() && cur_st) {
        std::string part = rem;
        std::string next;
        auto dp = rem.find('.');
        if (dp != std::string::npos) {
            part = rem.substr(0, dp);
            next = rem.substr(dp + 1);
        }
        const StructMember* mem = cur_st->get_member(part);
        if (!mem) return false;
        acc += mem->offset;
        if (next.empty()) {
            out_off = acc;
            out_w = mem->width;
            out_s = mem->is_signed;
            if (out_leaf_type) *out_leaf_type = mem->type_name;
            if (out_leaf_sm) *out_leaf_sm = mem;
            return true;
        }
        cur_st = find_struct(engine, scope, mem->type_name);
        rem = next;
    }
    return false;
}

bool AstNativeCodeGen::resolve_member_on_net(
    Engine& engine, const std::string& scope,
    const std::string& var_name, const std::string& net_type_name, uint32_t net_width,
    const std::string& member_path, ExpressionNode* idx_expr,
    bool has_mem_sel, ExpressionNode* mem_msb, ExpressionNode* mem_lsb,
    bool is_part_sel, bool is_plus_colon, bool is_minus_colon,
    uint32_t& out_off, uint32_t& out_w, bool& out_s,
    const LowerCtx* ctx,
    bool allow_member_arr,
    bool force_member_arr,
    std::string* out_leaf_type
) {
    std::string fp = member_path;
    auto dp = fp.find('.');
    if (dp != std::string::npos) fp = fp.substr(0, dp);

    auto& ee = engine.evaluator.get_expr_eval();
    const PackedStructType* st = nullptr;
    uint32_t elem_w = net_width;
    int64_t idx_val = 0;
    bool has_idx = (idx_expr != nullptr);
    if (has_idx && !eval_const_i64(idx_expr, engine, scope, idx_val, ctx)) return false;

    std::string tname = net_type_name;
    if (tname.empty()) {
        std::string full_n = scope.empty() ? var_name : (scope + "." + var_name);
        auto it_vt = engine.var_to_struct_type.find(full_n);
        if (it_vt != engine.var_to_struct_type.end()) tname = it_vt->second;
    }
    if (!tname.empty()) st = find_struct(engine, scope, tname);
    if (!st && !has_idx) {
        if (!tname.empty()) st = ee.find_struct_type_by_member(tname, fp, net_width, scope);
        if (!st && !scope.empty()) st = ee.find_struct_type_by_member(scope + "." + var_name, fp, net_width, scope);
        if (!st) st = ee.find_struct_type_by_member(var_name, fp, net_width, scope);
    }
    if (!st && has_idx) {
        std::string bare_tname = tname;
        auto brk = bare_tname.find('[');
        if (brk != std::string::npos) {
            bare_tname = bare_tname.substr(0, brk);
            while (!bare_tname.empty() && bare_tname.back() == ' ') bare_tname.pop_back();
        }
        if (!bare_tname.empty() && bare_tname != tname) st = find_struct(engine, scope, bare_tname);
        auto col = bare_tname.rfind("::");
        if (col != std::string::npos) bare_tname = bare_tname.substr(col + 2);
        const VariableDimMetadata* vdm = find_vdm(engine, scope, var_name);
        uint64_t expected_ew = 0;
        if (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].size() > 0 &&
            net_width % static_cast<uint32_t>(vdm->dimensions[0].size()) == 0) {
            expected_ew = net_width / static_cast<uint32_t>(vdm->dimensions[0].size());
        }
        if (!st) {
            for (const auto& kv : engine.struct_types) {
                if (kv.second.total_width > 0 && net_width % kv.second.total_width == 0 && kv.second.get_member(fp)) {
                    if (!bare_tname.empty() && kv.first.find(bare_tname) != std::string::npos) { st = &kv.second; break; }
                    if (bare_tname.empty() && expected_ew > 0 && kv.second.total_width == expected_ew) { st = &kv.second; break; }
                }
            }
        }
    }
    if (!st) return false;
    if (has_idx) {
        elem_w = st->total_width;
        if (elem_w == 0 || net_width % elem_w != 0) return false;
    }

    uint32_t m_off = 0, m_w = 0; bool m_s = false;
    const StructMember* leaf_sm = nullptr;
    if (!resolve_nested_member(engine, scope, st, member_path, m_off, m_w, m_s, out_leaf_type, &leaf_sm)) return false;

    uint32_t base_off = 0;
    if (has_idx) {
        const StructMember* sm_arr = (allow_member_arr && st->total_width == net_width && member_path.find('.') == std::string::npos)
                                       ? st->get_member(member_path)
                                       : nullptr;
        if (sm_arr &&
            (sm_arr->elem_width > 1 ||
             (force_member_arr &&
              sm_arr->elem_width == 1 && sm_arr->msb != sm_arr->lsb &&
              std::abs(sm_arr->msb - sm_arr->lsb) + 1 == static_cast<int64_t>(sm_arr->width))) &&
            sm_arr->width > sm_arr->elem_width && sm_arr->width % sm_arr->elem_width == 0) {
            int64_t rel = (sm_arr->msb >= sm_arr->lsb) ? (idx_val - sm_arr->lsb) : (sm_arr->lsb - idx_val);
            if (rel < 0 || static_cast<uint64_t>((rel + 1) * sm_arr->elem_width) > sm_arr->width) return false;
            m_off += static_cast<uint32_t>(rel) * sm_arr->elem_width;
            m_w = sm_arr->elem_width;
        } else {
            int64_t low = 0;
            const VariableDimMetadata* vdm = find_vdm(engine, scope, var_name);
            if (vdm && !vdm->dimensions.empty()) low = vdm->dimensions[0].low();
            int64_t rel = idx_val - low;
            if (rel < 0 || static_cast<uint64_t>((rel + 1) * elem_w) > net_width) return false;
            base_off = static_cast<uint32_t>(rel) * elem_w;
        }
    }
    m_off += base_off;

    if (has_mem_sel) {
        int64_t msb_v = 0, lsb_v = 0;
        if (!mem_msb || !eval_const_i64(mem_msb, engine, scope, msb_v, ctx)) return false;
        if (!is_part_sel) {
            uint32_t arr_ew = leaf_sm ? leaf_sm->elem_width : 0;
            if (arr_ew <= 1 && leaf_sm && !leaf_sm->type_name.empty()) {
                std::string bt = leaf_sm->type_name;
                if (auto bp = bt.find('['); bp != std::string::npos) {
                    bt = bt.substr(0, bp);
                    while (!bt.empty() && bt.back() == ' ') bt.pop_back();
                }
                if (const PackedStructType* sub_st = find_struct(engine, scope, bt)) {
                    if (sub_st->total_width > 0 && leaf_sm->width > sub_st->total_width &&
                        leaf_sm->width % sub_st->total_width == 0) {
                        arr_ew = sub_st->total_width;
                    }
                }
            }
            if (!has_idx && allow_member_arr && leaf_sm &&
                (arr_ew > 1 ||
                 (force_member_arr &&
                  arr_ew == 1 && leaf_sm->msb != leaf_sm->lsb &&
                  std::abs(leaf_sm->msb - leaf_sm->lsb) + 1 == static_cast<int64_t>(leaf_sm->width))) &&
                leaf_sm->width > arr_ew && arr_ew > 0 && leaf_sm->width % arr_ew == 0) {
                int64_t rel = (leaf_sm->msb >= leaf_sm->lsb) ? (msb_v - leaf_sm->lsb) : (leaf_sm->lsb - msb_v);
                if (rel < 0 || static_cast<uint64_t>((rel + 1) * arr_ew) > leaf_sm->width) return false;
                m_off += static_cast<uint32_t>(rel) * arr_ew;
                m_w = arr_ew;
            } else {
                if (msb_v < 0 || msb_v >= m_w) return false;
                m_off += static_cast<uint32_t>(msb_v);
                m_w = 1;
                m_s = false;
                if (out_leaf_type) out_leaf_type->clear();
            }
        } else {
            if (!mem_lsb || !eval_const_i64(mem_lsb, engine, scope, lsb_v, ctx)) return false;
            if (is_plus_colon) {
                if (msb_v < 0 || lsb_v <= 0 || msb_v + lsb_v > m_w) return false;
                m_off += static_cast<uint32_t>(msb_v);
                m_w = static_cast<uint32_t>(lsb_v);
            } else if (is_minus_colon) {
                int64_t lo = msb_v - lsb_v + 1;
                if (lo < 0 || lsb_v <= 0 || lo + lsb_v > m_w) return false;
                m_off += static_cast<uint32_t>(lo);
                m_w = static_cast<uint32_t>(lsb_v);
            } else {
                int64_t lo = std::min(msb_v, lsb_v);
                int64_t hi = std::max(msb_v, lsb_v);
                if (lo < 0 || hi >= m_w) return false;
                m_off += static_cast<uint32_t>(lo);
                m_w = static_cast<uint32_t>(hi - lo + 1);
            }
            m_s = false;
            if (out_leaf_type) out_leaf_type->clear();
        }
    }
    out_off = m_off;
    out_w = m_w;
    out_s = m_s;
    return true;
}

bool AstNativeCodeGen::resolve_net_slice_expr(
    ExpressionNode* expr, const LowerCtx& ctx,
    uint32_t& out_nid, uint32_t& out_off, uint32_t& out_w, bool& out_s, std::string& out_type
) {
    if (!expr) return false;
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (ctx.locals.count(id->name) || ctx.const_locals.count(id->name)) return false;
        size_t raw_nid = (id->is_bound && id->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(id->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, id->name);
        if (raw_nid == (size_t)-1 || raw_nid >= ctx.engine.netlist.size()) return false;
        size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
        const auto& net = ctx.engine.netlist[nid];
        if (net.width == 0 || net.type_name == "real" || net.type_name == "shortreal" || net.type_name == "string") return false;
        out_nid = static_cast<uint32_t>(nid);
        out_off = 0;
        out_w = net.width;
        out_s = net.is_signed;
        out_type = net.type_name;
        return true;
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        if (!ma->var_name.empty()) {
            if (ctx.locals.count(ma->var_name) || ctx.const_locals.count(ma->var_name)) return false;
            size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(ma->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, ma->var_name);
            if (raw_nid == (size_t)-1 || raw_nid >= ctx.engine.netlist.size()) return false;
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width == 0 || net.type_name == "real" || net.type_name == "shortreal" || net.type_name == "string") return false;
            if (!resolve_member_on_net(ctx.engine, ctx.scope, ma->var_name, net.type_name, net.width,
                                       ma->member_name, ma->index_expr.get(), ma->has_member_select,
                                       ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                       ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                       out_off, out_w, out_s, &ctx, true, true, &out_type)) return false;
            out_nid = static_cast<uint32_t>(nid);
            return true;
        }
        if (ma->index_expr) {
            uint32_t bnid = 0, boff = 0, bw = 0; bool bs = false; std::string btype;
            if (!resolve_net_slice_expr(ma->index_expr.get(), ctx, bnid, boff, bw, bs, btype)) return false;
            if (btype.empty()) return false;
            uint32_t soff = 0, sw = 0; bool ss = false; std::string stype;
            if (!resolve_member_on_net(ctx.engine, ctx.scope, "", btype, bw,
                                       ma->member_name, nullptr, ma->has_member_select,
                                       ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                       ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                       soff, sw, ss, &ctx, true, true, &stype)) return false;
            out_nid = bnid;
            out_off = boff + soff;
            out_w = sw;
            out_s = ss;
            out_type = stype;
            return true;
        }
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        if (idx->extra_indices.empty() && !idx->has_bit_select && !ctx.locals.count(idx->name) && !ctx.const_locals.count(idx->name)) {
            ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->msb_expr ? idx->msb_expr.get() : idx->index_expr.get());
            ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                    uint32_t slsb = 0, sw = 0;
                    if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                            vdm, net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0) {
                        out_nid = static_cast<uint32_t>(nid);
                        out_off = slsb;
                        out_w = sw;
                        out_s = false;
                        out_type = net.type_name;
                        if (auto bp = out_type.find('['); bp != std::string::npos) {
                            out_type = out_type.substr(0, bp);
                            while (!out_type.empty() && out_type.back() == ' ') out_type.pop_back();
                        }
                        return true;
                    }
                }
            } else {
                auto dp = idx->name.find('.');
                if (dp != std::string::npos) {
                    std::string vname = idx->name.substr(0, dp);
                    std::string mpath = idx->name.substr(dp + 1);
                    size_t vraw = ctx.engine.get_net_id(ctx.scope, vname);
                    if (vraw != (size_t)-1 && vraw < ctx.engine.netlist.size()) {
                        size_t nid = ctx.engine.get_canonical_net_id(vraw);
                        const auto& net = ctx.engine.netlist[nid];
                        if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                            if (resolve_member_on_net(ctx.engine, ctx.scope, vname, net.type_name, net.width,
                                                      mpath, nullptr, msb_e != nullptr, msb_e, lsb_e,
                                                      idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                                      out_off, out_w, out_s, &ctx, true, true, &out_type)) {
                                out_nid = static_cast<uint32_t>(nid);
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    return false;
}

bool AstNativeCodeGen::resolve_const_slice(
    ExpressionNode* msb_expr, ExpressionNode* lsb_expr,
    bool is_part_sel, bool is_plus_colon, bool is_minus_colon,
    const VariableDimMetadata* vdm, uint32_t container_w,
    Engine& engine, const std::string& scope,
    uint32_t& out_lsb, uint32_t& out_w,
    const LowerCtx* ctx
) {
    if (!msb_expr) return false;
    uint64_t elem_w = 1;
    if (vdm && vdm->dimensions.size() > 1) {
        for (size_t d = 1; d < vdm->dimensions.size(); ++d) {
            int64_t sz = vdm->dimensions[d].size();
            if (sz <= 0) return false;
            elem_w *= static_cast<uint64_t>(sz);
        }
        if (elem_w == 0 || elem_w > container_w) return false;
    }
    bool is_asc = (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].left < vdm->dimensions[0].right);
    int64_t base_low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
    int64_t base_high = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].high() : static_cast<int64_t>(container_w) - 1;
    int64_t msb_v = 0, lsb_v = 0;
    if (!eval_const_i64(msb_expr, engine, scope, msb_v, ctx)) return false;
    if (!is_part_sel) {
        int64_t rel = is_asc ? (base_high - msb_v) : (msb_v - base_low);
        if (rel < 0 || static_cast<uint64_t>((rel + 1) * elem_w) > container_w) return false;
        out_lsb = static_cast<uint32_t>(rel * elem_w);
        out_w = static_cast<uint32_t>(elem_w);
        return true;
    }
    if (is_asc) return false;
    if (!lsb_expr || !eval_const_i64(lsb_expr, engine, scope, lsb_v, ctx)) return false;
    if (is_plus_colon) {
        int64_t rel = msb_v - base_low;
        if (rel < 0 || lsb_v <= 0 || static_cast<uint64_t>((rel + lsb_v) * elem_w) > container_w) return false;
        out_lsb = static_cast<uint32_t>(rel * elem_w);
        out_w = static_cast<uint32_t>(lsb_v * elem_w);
        return true;
    }
    if (is_minus_colon) {
        int64_t rel = (msb_v - lsb_v + 1) - base_low;
        if (rel < 0 || lsb_v <= 0 || static_cast<uint64_t>((rel + lsb_v) * elem_w) > container_w) return false;
        out_lsb = static_cast<uint32_t>(rel * elem_w);
        out_w = static_cast<uint32_t>(lsb_v * elem_w);
        return true;
    }
    int64_t lo = std::min(msb_v, lsb_v) - base_low;
    int64_t hi = std::max(msb_v, lsb_v) - base_low;
    if (lo < 0 || static_cast<uint64_t>((hi + 1) * elem_w) > container_w) return false;
    out_lsb = static_cast<uint32_t>(lo * elem_w);
    out_w = static_cast<uint32_t>((hi - lo + 1) * elem_w);
    return true;
}

bool AstNativeCodeGen::lower_expr(
    ExpressionNode* node,
    LowerCtx& ctx,
    std::string& out_cpp,
    uint32_t& out_w,
    bool& out_s,
    uint32_t hint_w
) {
    if (!node) return false;

    if (auto num = dynamic_cast<NumberNode*>(node)) {
        if (num->is_real || !num->wide_aval.empty()) return false;
        if (num->is_unbased) {
            uint32_t w = hint_w;
            if (w == 0 || w > 64) return false;
            if (num->unbased_char == 'x' || num->unbased_char == 'z' || num->unbased_char == 'X' || num->unbased_char == 'Z') {
                return false;
            }
            out_w = w;
            out_s = false;
            out_cpp = (num->unbased_char == '1') ? mask_str(w) : "0ULL";
            return true;
        }
        if (num->bval != 0 || num->width > 64 || num->width == 0) return false;
        out_w = num->width;
        out_s = num->is_signed;
        out_cpp = u64_lit(num->aval);
        return true;
    }

    if (auto id = dynamic_cast<IdentifierNode*>(node)) {
        auto clit = ctx.const_locals.find(id->name);
        if (clit != ctx.const_locals.end()) {
            out_w = 32;
            out_s = (clit->second < 0);
            out_cpp = u64_lit(static_cast<uint64_t>(clit->second));
            return true;
        }
        auto lit = ctx.locals.find(id->name);
        if (lit != ctx.locals.end()) {
            out_w = lit->second.width;
            out_s = lit->second.is_signed;
            out_cpp = lit->second.cname;
            return true;
        }
        size_t raw_nid = (id->is_bound && id->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(id->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, id->name);
        if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width > 0 && net.width <= 64 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                out_w = net.width;
                out_s = net.is_signed;
                out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : (_cas_rt.nets_u64[" + std::to_string(nid) + "U] & " + mask_str(net.width) + "))";
                return true;
            }
            return false;
        }
        LogicVal cv;
        if (BytecodeCompiler::lookup_const_val(ctx.engine, ctx.scope, id->name, cv, true) &&
            !cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
            cv.width > 0 && cv.width <= 64) {
            out_w = cv.width;
            out_s = cv.is_signed;
            out_cpp = u64_lit(cv.aval);
            return true;
        }
        // Fallback to AST leaf eval for unresolved/complex identifiers
        if (!ctx.locals.empty() || !ctx.const_locals.empty()) return false;
        {
            uint32_t ei = ctx.reg_expr(node);
            uint32_t si = ctx.reg_scope(ctx.scope);
            out_w = 0;
            out_s = false;
            out_cpp = "cas_ast_leaf_u64(_eng, " + std::to_string(ei) + "U, " + std::to_string(si) + "U, _has_xz)";
            return true;
        }
        return false;
    }

    if (auto un = dynamic_cast<UnaryOpNode*>(node)) {
        std::string op_s;
        uint32_t op_w = 0; bool op_sgn = false;
        uint32_t op_hint = (un->op == "!" || un->op == "|") ? 0 : hint_w;
        if (lower_expr(un->operand.get(), ctx, op_s, op_w, op_sgn, op_hint)) {
            if (un->op == "!") {
                out_w = 1; out_s = false;
                out_cpp = "((" + op_s + ") == 0ULL ? 1ULL : 0ULL)";
                return true;
            }
            if (op_w > 0 && op_w <= 64) {
                if (un->op == "~") {
                    out_w = op_w; out_s = op_sgn;
                    out_cpp = "(~(" + op_s + ") & " + mask_str(op_w) + ")";
                    return true;
                }
                if (un->op == "-") {
                    out_w = op_w; out_s = op_sgn;
                    out_cpp = "((0ULL - (" + op_s + ")) & " + mask_str(op_w) + ")";
                    return true;
                }
                if (un->op == "|") {
                    out_w = 1; out_s = false;
                    out_cpp = "(((" + op_s + ") & " + mask_str(op_w) + ") != 0ULL ? 1ULL : 0ULL)";
                    return true;
                }
                if (un->op == "&") {
                    out_w = 1; out_s = false;
                    out_cpp = "(((" + op_s + ") & " + mask_str(op_w) + ") == " + mask_str(op_w) + " ? 1ULL : 0ULL)";
                    return true;
                }
                if (un->op == "^") {
                    out_w = 1; out_s = false;
                    out_cpp = "cas_parity64((" + op_s + ") & " + mask_str(op_w) + ")";
                    return true;
                }
            }
        } else if (un->op == "!") {
            std::vector<std::string> wvec;
            uint32_t ww = 0;
            if (lower_wide_expr(un->operand.get(), ctx, wvec, ww) && !wvec.empty()) {
                std::ostringstream wss;
                wss << "((";
                for (size_t k = 0; k < wvec.size(); ++k) {
                    if (k > 0) wss << " && ";
                    wss << "((" << wvec[k] << ") == 0ULL)";
                }
                wss << ") ? 1ULL : 0ULL)";
                out_w = 1; out_s = false;
                out_cpp = wss.str();
                return true;
            }
        }
        if (ctx.locals.empty() && ctx.const_locals.empty()) {
            uint32_t ei = ctx.reg_expr(node);
            uint32_t si = ctx.reg_scope(ctx.scope);
            out_w = 0;
            out_s = false;
            out_cpp = "cas_ast_leaf_u64(_eng, " + std::to_string(ei) + "U, " + std::to_string(si) + "U, _has_xz)";
            return true;
        }
        return false;
    }

    if (auto bin = dynamic_cast<BinaryOpNode*>(node)) {
        bool is_cmp_or_log = (bin->op == "==" || bin->op == "!=" || bin->op == "===" || bin->op == "!==" ||
                              bin->op == "<" || bin->op == "<=" || bin->op == ">" || bin->op == ">=" ||
                              bin->op == "&&" || bin->op == "||");
        uint32_t op_hint = is_cmp_or_log ? 0 : hint_w;
        std::string ls_cpp, rs_cpp;
        uint32_t lw = 0, rw = 0;
        bool l_sgn = false, r_sgn = false;
        if (lower_expr(bin->lhs.get(), ctx, ls_cpp, lw, l_sgn, op_hint) &&
            lower_expr(bin->rhs.get(), ctx, rs_cpp, rw, r_sgn, lw > 0 ? lw : op_hint)) {
            if (bin->op == "&&" || bin->op == "||") {
                out_w = 1; out_s = false;
                out_cpp = "(((" + ls_cpp + " != 0ULL) " + bin->op + " (" + rs_cpp + " != 0ULL)) ? 1ULL : 0ULL)";
                return true;
            }
            if (lw > 0 && rw > 0) {
                uint32_t w = std::max(lw, rw);
                if (w > 0 && w <= 64) {
                    bool is_s = l_sgn && r_sgn;
                    std::string la = (is_s && lw < w) ? ("cas_sign_extend64(" + ls_cpp + ", " + std::to_string(lw) + ", " + std::to_string(w) + ")") : ls_cpp;
                    std::string ra = (is_s && rw < w) ? ("cas_sign_extend64(" + rs_cpp + ", " + std::to_string(rw) + ", " + std::to_string(w) + ")") : rs_cpp;
                    if (bin->op == "&" || bin->op == "|" || bin->op == "^") {
                        out_w = w; out_s = is_s;
                        out_cpp = "((" + la + " " + bin->op + " " + ra + ") & " + mask_str(w) + ")";
                        return true;
                    }
                    if (bin->op == "^~" || bin->op == "~^") {
                        out_w = w; out_s = is_s;
                        out_cpp = "((~(" + la + " ^ " + ra + ")) & " + mask_str(w) + ")";
                        return true;
                    }
                    if (bin->op == "+" || bin->op == "-" || bin->op == "*") {
                        out_w = w; out_s = is_s;
                        out_cpp = "((" + la + " " + bin->op + " " + ra + ") & " + mask_str(w) + ")";
                        return true;
                    }
                    if (bin->op == "<<" || bin->op == ">>") {
                        out_w = lw; out_s = l_sgn;
                        out_cpp = "((" + rs_cpp + " >= 64ULL) ? 0ULL : ((" + ls_cpp + " " + bin->op + " " + rs_cpp + ") & " + mask_str(lw) + "))";
                        return true;
                    }
                    if (bin->op == "==" || bin->op == "!=" || bin->op == "===" || bin->op == "!==") {
                        std::string cop = (bin->op == "===" || bin->op == "==") ? "==" : "!=";
                        out_w = 1; out_s = false;
                        out_cpp = "(((" + la + " & " + mask_str(w) + ") " + cop + " (" + ra + " & " + mask_str(w) + ")) ? 1ULL : 0ULL)";
                        return true;
                    }
                    if (bin->op == "<" || bin->op == "<=" || bin->op == ">" || bin->op == ">=") {
                        out_w = 1; out_s = false;
                        if (is_s) {
                            std::string sa = (lw < 64) ? ("cas_sign_extend64(" + ls_cpp + ", " + std::to_string(lw) + ", 64)") : ls_cpp;
                            std::string sb = (rw < 64) ? ("cas_sign_extend64(" + rs_cpp + ", " + std::to_string(rw) + ", 64)") : rs_cpp;
                            out_cpp = "(((int64_t)(" + sa + ") " + bin->op + " (int64_t)(" + sb + ")) ? 1ULL : 0ULL)";
                        } else {
                            out_cpp = "((" + la + " " + bin->op + " " + ra + ") ? 1ULL : 0ULL)";
                        }
                        return true;
                    }
                }
            }
        } else if (bin->op == "==" || bin->op == "!=" || bin->op == "===" || bin->op == "!==") {
            std::vector<std::string> lw_vec, rw_vec;
            uint32_t lw_tot = 0, rw_tot = 0;
            if (lower_wide_expr(bin->lhs.get(), ctx, lw_vec, lw_tot) &&
                lower_wide_expr(bin->rhs.get(), ctx, rw_vec, rw_tot) &&
                !lw_vec.empty() && !rw_vec.empty()) {
                size_t nw = std::max(lw_vec.size(), rw_vec.size());
                bool is_eq = (bin->op == "==" || bin->op == "===");
                std::ostringstream wss;
                wss << "((";
                for (size_t k = 0; k < nw; ++k) {
                    if (k > 0) wss << (is_eq ? " && " : " || ");
                    std::string lterm = (k < lw_vec.size()) ? lw_vec[k] : "0ULL";
                    std::string rterm = (k < rw_vec.size()) ? rw_vec[k] : "0ULL";
                    wss << "((" << lterm << ") " << (is_eq ? "==" : "!=") << " (" << rterm << "))";
                }
                wss << ") ? 1ULL : 0ULL)";
                out_w = 1; out_s = false;
                out_cpp = wss.str();
                return true;
            }
        } else if ((bin->op == "&" || bin->op == "|" || bin->op == "^") && hint_w > 0 && hint_w <= 64) {
            std::vector<std::string> wvec;
            uint32_t ww = 0;
            if (lower_wide_expr(bin, ctx, wvec, ww) && !wvec.empty()) {
                out_w = hint_w; out_s = false;
                out_cpp = "((" + wvec[0] + ") & " + mask_str(hint_w) + ")";
                return true;
            }
        }
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(node)) {
        int64_t cond_c = 0;
        if (eval_const_i64(tern->condition.get(), ctx.engine, ctx.scope, cond_c, &ctx)) {
            ExpressionNode* taken = (cond_c != 0) ? tern->true_expr.get() : tern->false_expr.get();
            return lower_expr(taken, ctx, out_cpp, out_w, out_s, hint_w);
        }
        std::string c_cpp, t_cpp, f_cpp;
        uint32_t cw = 0, tw = 0, fw = 0;
        bool cs = false, ts = false, fs = false;
        if (lower_expr(tern->condition.get(), ctx, c_cpp, cw, cs, 0) &&
            lower_expr(tern->true_expr.get(), ctx, t_cpp, tw, ts, hint_w) &&
            lower_expr(tern->false_expr.get(), ctx, f_cpp, fw, fs, tw > 0 ? tw : hint_w) &&
            tw > 0 && fw > 0) {
            out_w = std::max(tw, fw);
            out_s = ts && fs;
            out_cpp = "((" + c_cpp + " != 0ULL) ? (" + t_cpp + ") : (" + f_cpp + "))";
            return true;
        }
    }

    if (auto ma = dynamic_cast<MemberAccessNode*>(node)) {
        if (ma->var_name.empty() && ma->index_expr) {
            uint32_t rnid = 0, roff = 0, rw = 0; bool rs = false; std::string rtype;
            if (resolve_net_slice_expr(ma, ctx, rnid, roff, rw, rs, rtype) && rw > 0 && rw <= 64) {
                const auto& rnet = ctx.engine.netlist[rnid];
                if (rnet.width <= 2048) ctx.read_nids.push_back(rnid);
                else ctx.has_unlowered_stmt = true;
                out_w = rw;
                out_s = rs;
                if (rnet.width <= 64) {
                    out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(rnid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(rnid) + "U] >> " + std::to_string(roff) + "U) & " + mask_str(rw) + "))";
                } else {
                    const char* fn = (rnet.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                    out_cpp = std::string(fn) + std::to_string(rnid) + "U, " + std::to_string(roff) + "U, " + std::to_string(rw) + "U, _has_xz)";
                }
                return true;
            }
            if (auto idx = dynamic_cast<IndexSelectNode*>(ma->index_expr.get())) {
                if (idx->extra_indices.empty() && !idx->has_bit_select && !idx->is_part_select) {
                    std::string scoped_mem;
                    if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, idx->name, scoped_mem)) {
                        ExpressionNode* ie = idx->msb_expr ? idx->msb_expr.get() : idx->index_expr.get();
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (!mptr->is_real && mptr->word_width > 0 && ie &&
                            lower_expr(ie, ctx, icpp, iw, is, 32) && iw > 0) {
                            uint32_t m_off = 0, m_w = 0; bool m_s = false;
                            if (resolve_member_on_net(ctx.engine, ctx.scope, idx->name, "", mptr->word_width,
                                                      ma->member_name, nullptr, ma->has_member_select,
                                                      ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                      ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                      m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 64) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                std::string idx_i64 = (is && iw < 64)
                                    ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                    : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                                out_w = m_w;
                                out_s = m_s;
                                out_cpp = "cas_read_mem_slice(" + std::to_string(mi) + "U, " + idx_i64 + ", " +
                                          std::to_string(m_off) + "U, " + std::to_string(m_w) + "U, _has_xz)";
                                return true;
                            }
                        }
                    }
                }
            }
        }
        uint64_t dummy_v = 0; uint32_t dummy_w = 0; bool dummy_s = false;
        if (!ma->index_expr && ctx.engine.get_net_id(ctx.scope, ma->var_name) == (size_t)-1 &&
            lookup_const_u64(ctx.engine, ctx.scope, ma->var_name, dummy_v, dummy_w, dummy_s)) {
            LogicVal cv = ctx.engine.evaluator.get_expr_eval().eval(ma, ctx.scope);
            if (!cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
                cv.width > 0 && cv.width <= 64) {
                out_w = cv.width;
                out_s = cv.is_signed;
                out_cpp = u64_lit(cv.aval);
                return true;
            }
        }
        LogicVal dummy_cv;
        if (!ma->index_expr && !ma->has_member_select && !ctx.locals.count(ma->var_name) &&
            ctx.engine.get_net_id(ctx.scope, ma->var_name) == (size_t)-1 &&
            BytecodeCompiler::lookup_const_val(ctx.engine, ctx.scope, ma->var_name, dummy_cv, true)) {
            LogicVal cv = ctx.engine.evaluator.get_expr_eval().eval(ma, ctx.scope);
            if (!cv.is_real && !cv.is_string && !cv.is_unpacked && cv.bval == 0 && cv.wide_bval.empty() &&
                cv.width > 0 && cv.width <= 64) {
                uint64_t mask = (cv.width >= 64) ? ~0ULL : ((1ULL << cv.width) - 1ULL);
                out_w = cv.width;
                out_s = cv.is_signed;
                out_cpp = u64_lit(cv.aval & mask);
                return true;
            }
        }
        if (auto lit = ctx.locals.find(ma->var_name); lit != ctx.locals.end()) {
            if (!lit->second.type_name.empty() && !ma->index_expr) {
                if (const PackedStructType* st = find_struct(ctx.engine, ctx.scope, lit->second.type_name)) {
                    uint32_t m_off = 0, m_w = 0; bool m_s = false;
                    if (resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, m_off, m_w, m_s) &&
                        m_w > 0 && m_w <= 64 && m_off + m_w <= lit->second.width) {
                        uint32_t f_off = m_off, f_w = m_w;
                        bool sel_ok = !ma->has_member_select;
                        if (ma->has_member_select && ma->member_msb_expr) {
                            uint32_t sl = 0, sw = 0;
                            if (resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                    ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                    nullptr, m_w, ctx.engine, ctx.scope, sl, sw, &ctx) &&
                                sw > 0 && sl + sw <= m_w) {
                                f_off = m_off + sl;
                                f_w = sw;
                                m_s = false;
                                sel_ok = true;
                            }
                        }
                        if (sel_ok) {
                            out_w = f_w;
                            out_s = m_s;
                            out_cpp = "((" + lit->second.cname + " >> " + std::to_string(f_off) + "U) & " + mask_str(f_w) + ")";
                            return true;
                        }
                    }
                }
            }
            return false;
        }
        if (!ma->index_expr) {
            size_t flat_nid = ctx.engine.get_net_id(ctx.scope, ma->var_name + "." + ma->member_name);
            if (flat_nid != (size_t)-1 && flat_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(flat_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    uint32_t slsb = 0, sw = net.width;
                    bool sel_ok = !ma->has_member_select;
                    if (ma->has_member_select && ma->member_msb_expr) {
                        const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, ma->var_name + "." + ma->member_name);
                        sel_ok = resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                     ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                     vdm, net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) &&
                                 sw > 0 && sw <= 64 && slsb + sw <= net.width;
                    }
                    if (sel_ok && sw <= 64) {
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        out_w = sw;
                        out_s = (!ma->has_member_select) && net.is_signed;
                        if (net.width <= 64) {
                            out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + "))";
                        } else {
                            const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                            out_cpp = std::string(fn) + std::to_string(nid) + "U, " + std::to_string(slsb) + "U, " + std::to_string(sw) + "U, _has_xz)";
                        }
                        return true;
                    }
                }
            }
        }
        std::string eff_var = ma->var_name;
        std::string eff_mem = ma->member_name;
        size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(ma->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, eff_var);
        if (raw_nid == (size_t)-1) {
            auto dot_p = eff_var.find('.');
            if (dot_p != std::string::npos) {
                std::string base_var = eff_var.substr(0, dot_p);
                std::string sub_mem = eff_var.substr(dot_p + 1);
                size_t base_nid = ctx.engine.get_net_id(ctx.scope, base_var);
                if (base_nid != (size_t)-1) {
                    raw_nid = base_nid;
                    eff_var = base_var;
                    eff_mem = sub_mem + "." + eff_mem;
                }
            }
        }
        if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                if (resolve_member_on_net(ctx.engine, ctx.scope, eff_var, net.type_name, net.width,
                                              eff_mem, ma->index_expr.get(), ma->has_member_select,
                                              ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                              ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                              m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 64) {
                    out_w = m_w;
                    out_s = m_s;
                    if (net.width <= 64) {
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + "))";
                    } else {
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                        out_cpp = std::string(fn) + std::to_string(nid) + "U, " + std::to_string(m_off) + "U, " + std::to_string(m_w) + "U, _has_xz)";
                    }
                    return true;
                }
                // Dynamic array-of-struct indexing: arr[idx].field or base.arr[idx].field
                if (ma->index_expr && !ma->has_member_select) {
                    std::string fp = ma->member_name;
                    auto dp = fp.find('.');
                    if (dp != std::string::npos) fp = fp.substr(0, dp);
                    uint32_t arr_base_off = 0, arr_total_w = net.width;
                    int64_t arr_low = 0; bool arr_is_asc = false;
                    const PackedStructType* st = nullptr;
                    if (auto dot_v = ma->var_name.find('.'); dot_v != std::string::npos) {
                        std::string base_v = ma->var_name.substr(0, dot_v);
                        std::string arr_mem = ma->var_name.substr(dot_v + 1);
                        std::string ptname = net.type_name;
                        const PackedStructType* parent_st = (!ptname.empty() && ptname != "logic" && ptname != "bit" && ptname != "reg")
                                                            ? find_struct(ctx.engine, ctx.scope, ptname) : nullptr;
                        if (!parent_st) {
                            auto it_net = ctx.engine.var_to_struct_type.find(net.name);
                            if (it_net != ctx.engine.var_to_struct_type.end()) ptname = it_net->second;
                            else {
                                std::string full_n = ctx.scope.empty() ? base_v : (ctx.scope + "." + base_v);
                                auto it_vt = ctx.engine.var_to_struct_type.find(full_n);
                                if (it_vt != ctx.engine.var_to_struct_type.end()) ptname = it_vt->second;
                                else {
                                    auto it_vt2 = ctx.engine.var_to_struct_type.find(base_v);
                                    if (it_vt2 != ctx.engine.var_to_struct_type.end()) ptname = it_vt2->second;
                                }
                            }
                            if (!ptname.empty()) {
                                parent_st = find_struct(ctx.engine, ctx.scope, ptname);
                                if (!parent_st) {
                                    auto ndot = net.name.rfind('.');
                                    if (ndot != std::string::npos) {
                                        parent_st = find_struct(ctx.engine, net.name.substr(0, ndot), ptname);
                                    }
                                }
                            }
                            if (!parent_st) {
                                for (const auto& kv : ctx.engine.struct_types) {
                                    if (kv.second.total_width == net.width && kv.second.get_member(arr_mem)) {
                                        parent_st = &kv.second;
                                        break;
                                    }
                                }
                            }
                        }
                        if (parent_st && parent_st->total_width == net.width) {
                            const StructMember* sm_arr = parent_st->get_member(arr_mem);
                            if (sm_arr) {
                                std::string fp = ma->member_name;
                                auto dp = fp.find('.');
                                if (dp != std::string::npos) fp = fp.substr(0, dp);
                                if (!sm_arr->type_name.empty()) {
                                    st = find_struct(ctx.engine, ctx.scope, sm_arr->type_name);
                                    if (st && (st->total_width == 0 || sm_arr->width % st->total_width != 0 || !st->get_member(fp))) {
                                        st = nullptr;
                                    }
                                    if (!st) {
                                        std::string dot_sfx = "." + sm_arr->type_name;
                                        std::string col_sfx = "::" + sm_arr->type_name;
                                        for (const auto& kv : ctx.engine.struct_types) {
                                            if (kv.second.total_width > 0 && sm_arr->width % kv.second.total_width == 0 && kv.second.get_member(fp)) {
                                                if (kv.first == sm_arr->type_name ||
                                                    (kv.first.size() > dot_sfx.size() && kv.first.compare(kv.first.size() - dot_sfx.size(), dot_sfx.size(), dot_sfx) == 0) ||
                                                    (kv.first.size() > col_sfx.size() && kv.first.compare(kv.first.size() - col_sfx.size(), col_sfx.size(), col_sfx) == 0)) {
                                                    st = &kv.second;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                }
                                uint32_t eff_ew = st ? st->total_width : sm_arr->elem_width;
                                if (eff_ew > 0 && sm_arr->width >= eff_ew && sm_arr->width % eff_ew == 0) {
                                    arr_base_off = sm_arr->offset;
                                    arr_total_w = sm_arr->offset + sm_arr->width;
                                    arr_low = sm_arr->lsb;
                                    arr_is_asc = (sm_arr->msb < sm_arr->lsb);
                                    if (!st) {
                                        for (const auto& kv : ctx.engine.struct_types) {
                                            if (kv.second.total_width == eff_ew && kv.second.get_member(fp)) {
                                                st = &kv.second; break;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        std::string tname = net.type_name;
                        if (auto bpos = tname.find('['); bpos != std::string::npos) {
                            tname = tname.substr(0, bpos);
                            while (!tname.empty() && tname.back() == ' ') tname.pop_back();
                        }
                        st = (!tname.empty() && tname != "logic" && tname != "bit" && tname != "reg")
                             ? find_struct(ctx.engine, ctx.scope, tname) : nullptr;
                        if (!st) {
                            auto it_net = ctx.engine.var_to_struct_type.find(net.name);
                            if (it_net != ctx.engine.var_to_struct_type.end()) tname = it_net->second;
                            else {
                                std::string full_n = ctx.scope.empty() ? ma->var_name : (ctx.scope + "." + ma->var_name);
                                auto it_vt = ctx.engine.var_to_struct_type.find(full_n);
                                if (it_vt != ctx.engine.var_to_struct_type.end()) tname = it_vt->second;
                                else {
                                    auto it_vt2 = ctx.engine.var_to_struct_type.find(ma->var_name);
                                    if (it_vt2 != ctx.engine.var_to_struct_type.end()) tname = it_vt2->second;
                                }
                            }
                            if (auto bpos = tname.find('['); bpos != std::string::npos) {
                                tname = tname.substr(0, bpos);
                                while (!tname.empty() && tname.back() == ' ') tname.pop_back();
                            }
                            if (!tname.empty() && tname != "logic" && tname != "bit" && tname != "reg") {
                                st = find_struct(ctx.engine, ctx.scope, tname);
                            }
                        }
                        if (!st && !tname.empty() && tname != "logic" && tname != "bit" && tname != "reg") {
                            for (const auto& kv : ctx.engine.struct_types) {
                                if (kv.second.total_width > 0 && net.width % kv.second.total_width == 0 &&
                                    kv.second.get_member(fp) && kv.first.find(tname) != std::string::npos) {
                                    st = &kv.second; break;
                                }
                            }
                        }
                        const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, ma->var_name);
                        std::string net_scope;
                        if (auto dp = net.name.rfind('.'); dp != std::string::npos) net_scope = net.name.substr(0, dp);
                        if (!st && (tname.empty() || tname == "logic" || tname == "bit" || tname == "reg")) {
                            std::string cur_s = net_scope;
                            while (!cur_s.empty()) {
                                auto it_s = ctx.engine.var_to_struct_type.find(cur_s + "." + ma->var_name);
                                if (it_s != ctx.engine.var_to_struct_type.end()) {
                                    tname = it_s->second;
                                    if (auto bpos = tname.find('['); bpos != std::string::npos) {
                                        tname = tname.substr(0, bpos);
                                        while (!tname.empty() && tname.back() == ' ') tname.pop_back();
                                    }
                                    st = find_struct(ctx.engine, net_scope, tname);
                                    if (!st) st = find_struct(ctx.engine, ctx.scope, tname);
                                    break;
                                }
                                auto dp2 = cur_s.rfind('.');
                                if (dp2 == std::string::npos) break;
                                cur_s = cur_s.substr(0, dp2);
                            }
                        }
                        if (!st) {
                            uint32_t elem_w_hint = 0;
                            if (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].size() > 0 &&
                                net.width % vdm->dimensions[0].size() == 0) {
                                elem_w_hint = static_cast<uint32_t>(net.width / vdm->dimensions[0].size());
                            }
                            if (elem_w_hint > 0) {
                                if (!net_scope.empty()) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, elem_w_hint, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, elem_w_hint, ctx.scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member("", fp, elem_w_hint, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member("", fp, elem_w_hint, ctx.scope);
                            }
                            if (!st) {
                                if (!net_scope.empty()) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, 0, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, 0, ctx.scope);
                                if (st && (st->total_width == 0 || net.width < st->total_width || (net.width % st->total_width != 0))) st = nullptr;
                            }
                        }
                        if (!st && net.width > 64) {
                            const PackedStructType* uniq_st = nullptr;
                            size_t matches = 0;
                            bool all_same = true;
                            uint32_t first_tw = 0, first_off = 0, first_w = 0;
                            for (const auto& kv : ctx.engine.struct_types) {
                                if (kv.second.total_width > 0 && net.width % kv.second.total_width == 0 &&
                                    kv.second.get_member(fp)) {
                                    uint32_t mo = 0, mw = 0; bool ms = false;
                                    if (resolve_nested_member(ctx.engine, ctx.scope, &kv.second, ma->member_name, mo, mw, ms) && mw > 0) {
                                        if (matches == 0) {
                                            uniq_st = &kv.second;
                                            first_tw = kv.second.total_width;
                                            first_off = mo;
                                            first_w = mw;
                                        } else if (kv.second.total_width != first_tw || mo != first_off || mw != first_w) {
                                            all_same = false;
                                        }
                                        matches++;
                                    }
                                }
                            }
                            if (matches >= 1 && (matches == 1 || all_same)) st = uniq_st;
                        }
                        arr_low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                        arr_is_asc = (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].left < vdm->dimensions[0].right);
                    }
                    uint32_t fm_off = 0, fm_w = 0; bool fm_s = false;
                    if (st && st->total_width > 0 && arr_total_w <= net.width &&
                        resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, fm_off, fm_w, fm_s) &&
                        fm_w > 0) {
                        bool ms_ok = !ma->has_member_select;
                        if (ma->has_member_select && ma->member_msb_expr) {
                            uint32_t in_off = 0, in_w = 0;
                            if (resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                    ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                    nullptr, fm_w, ctx.engine, ctx.scope, in_off, in_w, &ctx) &&
                                in_w > 0 && in_off + in_w <= fm_w) {
                                fm_off += in_off;
                                fm_w = in_w;
                                fm_s = false;
                                ms_ok = true;
                            }
                        }
                        if (ms_ok && fm_w <= 64) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(ma->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                            if (!arr_is_asc) {
                                uint32_t elem_w = st->total_width;
                                out_w = fm_w; out_s = fm_s;
                                if (net.width <= 64) {
                                    out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(arr_low) + "LL); uint64_t _b = (uint64_t)(" + std::to_string(arr_base_off) + "LL + _i * " + std::to_string(elem_w) + "LL + " + std::to_string(fm_off) + "LL); return (_i >= 0 && _b + " + std::to_string(fm_w) + "ULL <= " + std::to_string(arr_total_w) + "ULL) ? (_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> (uint32_t)_b) & " + mask_str(fm_w) + ")) : 0ULL; }())";
                                } else {
                                    const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                    out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(arr_low) + "LL); uint64_t _b = (uint64_t)(" + std::to_string(arr_base_off) + "LL + _i * " + std::to_string(elem_w) + "LL + " + std::to_string(fm_off) + "LL); return (_i >= 0 && _b + " + std::to_string(fm_w) + "ULL <= " + std::to_string(arr_total_w) + "ULL) ? " + std::string(fn) + std::to_string(nid) + "U, (uint32_t)_b, " + std::to_string(fm_w) + "U, _has_xz) : 0ULL; }())";
                                }
                                ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                return true;
                            }
                        }
                        }
                    }
                }
            } else if (!ctx.for_fixpoint && ma->index_expr && !ctx.locals.count(ma->var_name)) {
                std::string scoped_mem;
                if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, ma->var_name, scoped_mem)) {
                    if (!mptr->is_real && mptr->word_width > 0) {
                        const PackedStructType* st = nullptr;
                        std::string tname;
                        auto it1 = ctx.engine.var_to_struct_type.find(scoped_mem);
                        if (it1 != ctx.engine.var_to_struct_type.end()) tname = it1->second;
                        else {
                            auto it2 = ctx.engine.var_to_struct_type.find(ma->var_name);
                            if (it2 != ctx.engine.var_to_struct_type.end()) tname = it2->second;
                        }
                        if (!tname.empty()) st = find_struct(ctx.engine, ctx.scope, tname);
                        if (!st) {
                            std::string fp = ma->member_name;
                            auto dp = fp.find('.');
                            if (dp != std::string::npos) fp = fp.substr(0, dp);
                            for (const auto& pair : ctx.engine.struct_types) {
                                if (pair.second.total_width == mptr->word_width && pair.second.get_member(fp)) {
                                    st = &pair.second;
                                    break;
                                }
                            }
                        }
                        uint32_t m_off = 0, m_w = 0; bool m_s = false;
                        if (st && resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, m_off, m_w, m_s) &&
                            m_w > 0) {
                            bool ms_ok = !ma->has_member_select;
                            if (ma->has_member_select && ma->member_msb_expr) {
                                uint32_t in_off = 0, in_w = 0;
                                if (resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                        ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                        nullptr, m_w, ctx.engine, ctx.scope, in_off, in_w, &ctx) &&
                                    in_w > 0 && in_off + in_w <= m_w) {
                                    m_off += in_off;
                                    m_w = in_w;
                                    m_s = false;
                                    ms_ok = true;
                                }
                            }
                            if (ms_ok && m_w <= 64) {
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            if (lower_expr(ma->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                std::string idx_i64 = (is && iw < 64)
                                    ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                    : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                                out_w = m_w;
                                out_s = m_s;
                                if (mptr->word_width <= 64) {
                                    out_cpp = "((cas_read_mem_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", _has_xz) >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + ")";
                                } else {
                                    out_cpp = "cas_read_mem_slice_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", " + std::to_string(m_off) + "U, " + std::to_string(m_w) + "U, _has_xz)";
                                }
                                return true;
                            }
                            }
                        }
                    }
                } else if (int64_t elem_cidx = 0; eval_const_i64(ma->index_expr.get(), ctx.engine, ctx.scope, elem_cidx, &ctx)) {
                    size_t el_raw = ctx.engine.get_net_id(ctx.scope, ma->var_name + "[" + std::to_string(elem_cidx) + "]");
                    if (el_raw != (size_t)-1 && el_raw < ctx.engine.netlist.size()) {
                        size_t el_nid = ctx.engine.get_canonical_net_id(el_raw);
                        const auto& el_net = ctx.engine.netlist[el_nid];
                        uint32_t m_off = 0, m_w = 0; bool m_s = false;
                        if (el_net.width > 0 && el_net.type_name != "real" && el_net.type_name != "shortreal" && el_net.type_name != "string" &&
                            resolve_member_on_net(ctx.engine, ctx.scope, ma->var_name + "[" + std::to_string(elem_cidx) + "]",
                                                  el_net.type_name, el_net.width, ma->member_name, nullptr,
                                                  ma->has_member_select, ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                  ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                  m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 64) {
                            ctx.read_nids.push_back(static_cast<uint32_t>(el_nid));
                            out_w = m_w;
                            out_s = m_s;
                            if (el_net.width <= 64) {
                                out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(el_nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(el_nid) + "U] >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + "))";
                            } else {
                                const char* fn = (el_net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                out_cpp = std::string(fn) + std::to_string(el_nid) + "U, " + std::to_string(m_off) + "U, " + std::to_string(m_w) + "U, _has_xz)";
                            }
                            return true;
                        }
                    }
                    size_t flat_el_raw = ctx.engine.get_net_id(ctx.scope, ma->var_name + "[" + std::to_string(elem_cidx) + "]." + ma->member_name);
                    if (flat_el_raw != (size_t)-1 && flat_el_raw < ctx.engine.netlist.size()) {
                        size_t el_nid = ctx.engine.get_canonical_net_id(flat_el_raw);
                        const auto& el_net = ctx.engine.netlist[el_nid];
                        if (el_net.width > 0 && el_net.type_name != "real" && el_net.type_name != "shortreal" && el_net.type_name != "string") {
                            uint32_t slsb = 0, sw = el_net.width;
                            bool sel_ok = !ma->has_member_select;
                            if (ma->has_member_select && ma->member_msb_expr) {
                                sel_ok = resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                             ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                             nullptr, el_net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) &&
                                         sw > 0 && sw <= 64 && slsb + sw <= el_net.width;
                            }
                            if (sel_ok && sw <= 64) {
                                ctx.read_nids.push_back(static_cast<uint32_t>(el_nid));
                                out_w = sw;
                                out_s = (!ma->has_member_select) && el_net.is_signed;
                                if (el_net.width <= 64) {
                                    out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(el_nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(el_nid) + "U] >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + "))";
                                } else {
                                    const char* fn = (el_net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                    out_cpp = std::string(fn) + std::to_string(el_nid) + "U, " + std::to_string(slsb) + "U, " + std::to_string(sw) + "U, _has_xz)";
                                }
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(node)) {
        if (idx->extra_indices.empty()) {
            std::string base_cpp;
            uint32_t container_w = 0;
            size_t wide_nid = (size_t)-1;
            const VariableDimMetadata* vdm = nullptr;
            bool base_ok = false;
            auto lit = ctx.locals.find(idx->name);
            if (lit != ctx.locals.end()) {
                base_cpp = lit->second.cname;
                container_w = lit->second.width;
                base_ok = (container_w > 0 && container_w <= 64);
            } else {
                size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                     ? static_cast<size_t>(idx->cached_net_id)
                                     : ctx.engine.get_net_id(ctx.scope, idx->name);
                if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                    size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                    const auto& net = ctx.engine.netlist[nid];
                    if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                        container_w = net.width;
                        vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                        if (net.width <= 64) {
                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                            base_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : (_cas_rt.nets_u64[" + std::to_string(nid) + "U] & " + mask_str(net.width) + "))";
                        } else {
                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                            wide_nid = nid;
                        }
                        base_ok = true;
                    }
                } else if (auto dot_p = idx->name.find('.'); dot_p != std::string::npos) {
                    std::string base_var = idx->name.substr(0, dot_p);
                    std::string mem_path = idx->name.substr(dot_p + 1);
                    if (auto lit2 = ctx.locals.find(base_var); lit2 != ctx.locals.end()) {
                        if (!lit2->second.type_name.empty()) {
                            if (const PackedStructType* st = find_struct(ctx.engine, ctx.scope, lit2->second.type_name)) {
                                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                                if (resolve_nested_member(ctx.engine, ctx.scope, st, mem_path, m_off, m_w, m_s) &&
                                    m_w > 0 && m_w <= 64 && m_off + m_w <= lit2->second.width) {
                                    container_w = m_w;
                                    base_cpp = "((" + lit2->second.cname + " >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + ")";
                                    base_ok = true;
                                }
                            }
                        }
                        } else {
                            size_t b_raw = ctx.engine.get_net_id(ctx.scope, base_var);
                            if (b_raw != (size_t)-1 && b_raw < ctx.engine.netlist.size()) {
                                size_t nid = ctx.engine.get_canonical_net_id(b_raw);
                                const auto& net = ctx.engine.netlist[nid];
                                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                                    resolve_member_on_net(ctx.engine, ctx.scope, base_var, net.type_name, net.width,
                                                          mem_path, nullptr, false, nullptr, nullptr,
                                                          false, false, false, m_off, m_w, m_s, &ctx, true) &&
                                    m_w > 0 && m_off + m_w <= net.width) {
                                    if (m_w <= 64) {
                                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                        container_w = m_w;
                                        if (net.width <= 64) {
                                            base_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + "))";
                                        } else {
                                            const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                            base_cpp = std::string(fn) + std::to_string(nid) + "U, " + std::to_string(m_off) + "U, " + std::to_string(m_w) + "U, _has_xz)";
                                        }
                                        base_ok = true;
                                    } else if (!idx->has_bit_select && !idx->is_part_select) {
                                        ExpressionNode* sel_e = idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get();
                                        uint32_t sub_off = 0, sub_w = 0; bool sub_s = false;
                                        if (sel_e &&
                                            resolve_member_on_net(ctx.engine, ctx.scope, base_var, net.type_name, net.width,
                                                                  mem_path, sel_e, true, sel_e, nullptr,
                                                                  false, false, false, sub_off, sub_w, sub_s, &ctx, true) &&
                                            sub_w > 0 && sub_w <= 64 && sub_off + sub_w <= net.width) {
                                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                            out_w = sub_w;
                                            out_s = sub_s;
                                            const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                            out_cpp = std::string(fn) + std::to_string(nid) + "U, " + std::to_string(sub_off) + "U, " + std::to_string(sub_w) + "U, _has_xz)";
                                            return true;
                                        }
                                    }
                                }
                            }
                        }
                }
            }
            if (base_ok) {
                auto resolve_inner_bit = [&](uint32_t outer_w, uint32_t& in_off, uint32_t& in_w) -> bool {
                    if (!idx->has_bit_select) { in_off = 0; in_w = outer_w; return true; }
                    if (!idx->bit_msb_expr) return false;
                    VariableDimMetadata sub_vdm;
                    const VariableDimMetadata* sv = nullptr;
                    if (vdm && vdm->dimensions.size() >= 2) {
                        sub_vdm.dimensions.assign(vdm->dimensions.begin() + 1, vdm->dimensions.end());
                        sv = &sub_vdm;
                    }
                    return resolve_const_slice(idx->bit_msb_expr.get(), idx->bit_lsb_expr.get(),
                                               idx->bit_lsb_expr != nullptr, idx->is_plus_colon, idx->is_minus_colon,
                                               sv, outer_w, ctx.engine, ctx.scope, in_off, in_w, &ctx);
                };
                ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get());
                ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                uint32_t slsb = 0, sw = 0;
                if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select,
                                        idx->is_part_select && idx->is_plus_colon,
                                        idx->is_part_select && idx->is_minus_colon,
                                        vdm, container_w, ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0) {
                    uint32_t in_off = 0, in_w = 0;
                    if (resolve_inner_bit(sw, in_off, in_w) && in_w > 0 && in_w <= 64 && slsb + in_off + in_w <= container_w) {
                        uint32_t flsb = slsb + in_off;
                        out_w = in_w;
                        out_s = false;
                        if (wide_nid != (size_t)-1) {
                            const char* fn = (container_w > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                            out_cpp = std::string(fn) + std::to_string(wide_nid) + "U, " + std::to_string(flsb) + "U, " + std::to_string(in_w) + "U, _has_xz)";
                        } else {
                            out_cpp = "((" + base_cpp + " >> " + std::to_string(flsb) + "U) & " + mask_str(in_w) + ")";
                        }
                        return true;
                    }
                    if (idx->has_bit_select && idx->bit_msb_expr &&
                        (!vdm || vdm->dimensions.size() <= 2)) {
                        int64_t in_w_val = 1;
                        bool dyn_bit_ok = (!idx->bit_lsb_expr);
                        if (!dyn_bit_ok && (idx->is_plus_colon || idx->is_minus_colon) && idx->bit_lsb_expr) {
                            dyn_bit_ok = eval_const_i64(idx->bit_lsb_expr.get(), ctx.engine, ctx.scope, in_w_val, &ctx) &&
                                         in_w_val > 0 && in_w_val <= 64;
                        }
                        if (dyn_bit_ok) {
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            if (lower_expr(idx->bit_msb_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                                int64_t in_low = (vdm && vdm->dimensions.size() >= 2) ? vdm->dimensions[1].low() : 0;
                                bool in_desc = (!vdm || vdm->dimensions.size() < 2 || vdm->dimensions[1].left >= vdm->dimensions[1].right);
                                if (in_desc) {
                                    uint32_t iw_u = static_cast<uint32_t>(in_w_val);
                                    out_w = iw_u; out_s = false;
                                    std::string lo_expr = idx->is_minus_colon
                                        ? ("((int64_t)(" + icpp + ") - " + std::to_string(in_w_val - 1) + "LL - (" + std::to_string(in_low) + "LL))")
                                        : ("((int64_t)(" + icpp + ") - (" + std::to_string(in_low) + "LL))");
                                    if (wide_nid != (size_t)-1) {
                                        const char* fn = (container_w > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                        out_cpp = "([&]() -> uint64_t { int64_t _ib = " + lo_expr + "; return (_ib >= 0 && (uint64_t)_ib + " + std::to_string(iw_u) + "ULL <= " + std::to_string(sw) + "ULL) ? " + std::string(fn) + std::to_string(wide_nid) + "U, " + std::to_string(slsb) + "U + (uint32_t)_ib, " + std::to_string(iw_u) + "U, _has_xz) : 0ULL; }())";
                                    } else {
                                        out_cpp = "([&]() -> uint64_t { int64_t _ib = " + lo_expr + "; return (_ib >= 0 && (uint64_t)_ib + " + std::to_string(iw_u) + "ULL <= " + std::to_string(sw) + "ULL) ? (((" + base_cpp + ") >> (" + std::to_string(slsb) + "U + (uint32_t)_ib)) & " + mask_str(iw_u) + ") : 0ULL; }())";
                                    }
                                    return true;
                                }
                            }
                        }
                    }
                }
                ExpressionNode* dyn_idx = idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get();
                if (!idx->is_part_select && dyn_idx) {
                    uint64_t elem_w = 1;
                    bool dim_ok = true;
                    if (vdm && vdm->dimensions.size() > 1) {
                        for (size_t d = 1; d < vdm->dimensions.size(); ++d) {
                            int64_t sz = vdm->dimensions[d].size();
                            if (sz <= 0) { dim_ok = false; break; }
                            elem_w *= static_cast<uint64_t>(sz);
                        }
                    }
                    uint32_t in_off = 0, in_w = 0;
                    if (dim_ok && elem_w > 0 && elem_w <= 0xFFFFFFFFULL &&
                        resolve_inner_bit(static_cast<uint32_t>(elem_w), in_off, in_w) && in_w > 0 && in_w <= 64) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(dyn_idx, ctx, icpp, iw, is, 32) && iw > 0) {
                            bool desc = (!vdm || vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right);
                            std::string idx_expr_cpp = desc
                                ? ("((int64_t)(" + icpp + ") - (" + std::to_string((vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0) + "LL))")
                                : ("((" + std::to_string(vdm->dimensions[0].high()) + "LL) - (int64_t)(" + icpp + "))");
                            out_w = in_w; out_s = false;
                            if (wide_nid != (size_t)-1) {
                                const char* fn = (container_w > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                out_cpp = "([&]() -> uint64_t { int64_t _i = " + idx_expr_cpp + "; uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL) + " + std::to_string(in_off) + "ULL; return (_i >= 0 && _b + " + std::to_string(in_w) + "ULL <= " + std::to_string(container_w) + "ULL) ? " + std::string(fn) + std::to_string(wide_nid) + "U, (uint32_t)_b, " + std::to_string(in_w) + "U, _has_xz) : 0ULL; }())";
                            } else {
                                out_cpp = "([&]() -> uint64_t { int64_t _i = " + idx_expr_cpp + "; uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL) + " + std::to_string(in_off) + "ULL; return (_i >= 0 && _b + " + std::to_string(in_w) + "ULL <= " + std::to_string(container_w) + "ULL) ? (((" + base_cpp + ") >> (uint32_t)_b) & " + mask_str(in_w) + ") : 0ULL; }())";
                            }
                            return true;
                        }
                    }
                }
                if (!idx->has_bit_select && idx->is_part_select && (idx->is_plus_colon || idx->is_minus_colon) && idx->msb_expr && idx->lsb_expr &&
                    (!vdm || (vdm->dimensions.size() <= 1 && (vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right)))) {
                    int64_t sw_val = 0;
                    if (eval_const_i64(idx->lsb_expr.get(), ctx.engine, ctx.scope, sw_val) && sw_val > 0 && sw_val <= 64) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(idx->msb_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                            int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                            uint32_t psw = static_cast<uint32_t>(sw_val);
                            out_w = psw; out_s = false;
                            std::string lo_expr = idx->is_minus_colon
                                ? ("((int64_t)(" + icpp + ") - " + std::to_string(sw_val - 1) + "LL - (" + std::to_string(low) + "LL))")
                                : ("((int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL))");
                            if (wide_nid != (size_t)-1) {
                                out_cpp = "([&]() -> uint64_t { int64_t _b = " + lo_expr + "; return (_b >= 0 && (uint64_t)_b + " + std::to_string(psw) + "ULL <= " + std::to_string(container_w) + "ULL) ? cas_read_wide_slice_u64(" + std::to_string(wide_nid) + "U, (uint32_t)_b, " + std::to_string(psw) + "U, _has_xz) : 0ULL; }())";
                            } else {
                                out_cpp = "([&]() -> uint64_t { int64_t _b = " + lo_expr + "; return (_b >= 0 && (uint64_t)_b + " + std::to_string(psw) + "ULL <= " + std::to_string(container_w) + "ULL) ? (((" + base_cpp + ") >> (uint32_t)_b) & " + mask_str(psw) + ") : 0ULL; }())";
                            }
                            return true;
                        }
                    }
                }
            }
        } else if (idx->extra_indices.size() == 1 && !idx->is_part_select && !idx->has_bit_select && !ctx.locals.count(idx->name)) {
            ExpressionNode* d0_expr = idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get();
            ExpressionNode* d1_expr = idx->extra_indices[0].get();
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (d0_expr && d1_expr && raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                    vdm && vdm->dimensions.size() >= 2) {
                    int64_t sz0 = vdm->dimensions[0].size();
                    int64_t sz1 = vdm->dimensions[1].size();
                    uint64_t elem_w1 = 1;
                    bool dim_ok = (sz0 > 0 && sz1 > 0);
                    for (size_t d = 2; d < vdm->dimensions.size(); ++d) {
                        int64_t sz = vdm->dimensions[d].size();
                        if (sz <= 0) { dim_ok = false; break; }
                        elem_w1 *= static_cast<uint64_t>(sz);
                    }
                    if (dim_ok && elem_w1 > 0 && elem_w1 <= 64 &&
                        static_cast<uint64_t>(sz0) * static_cast<uint64_t>(sz1) * elem_w1 <= net.width) {
                        std::string c0, c1; uint32_t w0 = 0, w1 = 0; bool s0 = false, s1 = false;
                        if (lower_expr(d0_expr, ctx, c0, w0, s0, 32) && w0 > 0 &&
                            lower_expr(d1_expr, ctx, c1, w1, s1, 32) && w1 > 0) {
                            uint32_t ew = static_cast<uint32_t>(elem_w1);
                            bool desc0 = (vdm->dimensions[0].left >= vdm->dimensions[0].right);
                            bool desc1 = (vdm->dimensions[1].left >= vdm->dimensions[1].right);
                            std::string i0_expr = desc0
                                ? ("((int64_t)(" + c0 + ") - (" + std::to_string(vdm->dimensions[0].low()) + "LL))")
                                : ("((" + std::to_string(vdm->dimensions[0].high()) + "LL) - (int64_t)(" + c0 + "))");
                            std::string i1_expr = desc1
                                ? ("((int64_t)(" + c1 + ") - (" + std::to_string(vdm->dimensions[1].low()) + "LL))")
                                : ("((" + std::to_string(vdm->dimensions[1].high()) + "LL) - (int64_t)(" + c1 + "))");
                            uint64_t stride0 = static_cast<uint64_t>(sz1) * elem_w1;
                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                            out_w = ew; out_s = false;
                            if (net.width <= 64) {
                                std::string base_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : (_cas_rt.nets_u64[" + std::to_string(nid) + "U] & " + mask_str(net.width) + "))";
                                out_cpp = "([&]() -> uint64_t { int64_t _i0 = " + i0_expr + ", _i1 = " + i1_expr + "; uint64_t _b = (uint64_t)_i0 * " + std::to_string(stride0) + "ULL + (uint64_t)_i1 * " + std::to_string(ew) + "ULL; return (_i0 >= 0 && _i0 < " + std::to_string(sz0) + "LL && _i1 >= 0 && _i1 < " + std::to_string(sz1) + "LL && _b + " + std::to_string(ew) + "ULL <= " + std::to_string(net.width) + "ULL) ? (((" + base_cpp + ") >> (uint32_t)_b) & " + mask_str(ew) + ") : 0ULL; }())";
                            } else {
                                const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                out_cpp = "([&]() -> uint64_t { int64_t _i0 = " + i0_expr + ", _i1 = " + i1_expr + "; uint64_t _b = (uint64_t)_i0 * " + std::to_string(stride0) + "ULL + (uint64_t)_i1 * " + std::to_string(ew) + "ULL; return (_i0 >= 0 && _i0 < " + std::to_string(sz0) + "LL && _i1 >= 0 && _i1 < " + std::to_string(sz1) + "LL && _b + " + std::to_string(ew) + "ULL <= " + std::to_string(net.width) + "ULL) ? " + std::string(fn) + std::to_string(nid) + "U, (uint32_t)_b, " + std::to_string(ew) + "U, _has_xz) : 0ULL; }())";
                            }
                            return true;
                        }
                    }
                }
            }
        }
        if (!ctx.for_fixpoint && idx->is_part_select && idx->is_plus_colon && !idx->has_bit_select &&
            idx->extra_indices.empty() && !ctx.locals.count(idx->name) && idx->msb_expr && idx->lsb_expr) {
            std::string scoped_mem;
            if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, idx->name, scoped_mem)) {
                int64_t cnt = 0;
                if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 64 &&
                    eval_const_i64(idx->lsb_expr.get(), ctx.engine, ctx.scope, cnt, &ctx) &&
                    cnt > 0 && static_cast<uint64_t>(cnt) * mptr->word_width <= 64) {
                    std::string icpp; uint32_t iw = 0; bool is = false;
                    if (lower_expr(idx->msb_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                        uint32_t tot_w = static_cast<uint32_t>(cnt) * mptr->word_width;
                        std::string idx_i64 = (is && iw < 64)
                            ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                            : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                        out_w = tot_w;
                        out_s = false;
                        std::ostringstream oss;
                        oss << "([&]() -> uint64_t { int64_t _b = " << idx_i64 << "; uint64_t _acc = 0ULL;";
                        for (int64_t k = 0; k < cnt; ++k) {
                            oss << " _acc |= (cas_read_mem_u64(" << mi << "U, _b + " << k << "LL, _has_xz) & "
                                << mask_str(mptr->word_width) << ") << " << (k * mptr->word_width) << "U;";
                        }
                        oss << " return _acc & " << mask_str(tot_w) << "; }())";
                        out_cpp = oss.str();
                        return true;
                    }
                }
            }
        }
        if (!ctx.for_fixpoint && !idx->is_part_select && idx->extra_indices.empty() && !ctx.locals.count(idx->name)) {
            if (ExpressionNode* mem_idx_e = idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get()) {
                std::string scoped_mem;
                if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, idx->name, scoped_mem)) {
                    if (!mptr->is_real && mptr->word_width > 0) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(mem_idx_e, ctx, icpp, iw, is, 32) && iw > 0) {
                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                        std::string idx_i64 = (is && iw < 64)
                            ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                            : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                        if (!idx->has_bit_select) {
                            if (mptr->word_width <= 64) {
                                out_w = mptr->word_width;
                                out_s = false;
                                out_cpp = "(cas_read_mem_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", _has_xz) & " + mask_str(mptr->word_width) + ")";
                                return true;
                            }
                        } else if (idx->bit_msb_expr) {
                            uint32_t blsb = 0, bw = 0;
                            if (resolve_const_slice(idx->bit_msb_expr.get(), idx->bit_lsb_expr.get(),
                                                    idx->bit_lsb_expr != nullptr, idx->is_plus_colon, idx->is_minus_colon,
                                                    nullptr, mptr->word_width, ctx.engine, ctx.scope, blsb, bw, &ctx) &&
                                bw > 0 && bw <= 64 && blsb + bw <= mptr->word_width) {
                                out_w = bw; out_s = false;
                                if (mptr->word_width <= 64) {
                                    out_cpp = "((cas_read_mem_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", _has_xz) >> " + std::to_string(blsb) + "U) & " + mask_str(bw) + ")";
                                } else {
                                    out_cpp = "cas_read_mem_slice_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", " + std::to_string(blsb) + "U, " + std::to_string(bw) + "U, _has_xz)";
                                }
                                return true;
                            }
                            int64_t bw_val = 1;
                            bool dyn_ok = (!idx->bit_lsb_expr);
                            if (!dyn_ok && (idx->is_plus_colon || idx->is_minus_colon) && idx->bit_lsb_expr) {
                                dyn_ok = eval_const_i64(idx->bit_lsb_expr.get(), ctx.engine, ctx.scope, bw_val, &ctx) &&
                                         bw_val > 0 && bw_val <= 64;
                            }
                            if (dyn_ok) {
                                std::string bcpp; uint32_t biw = 0; bool bis = false;
                                if (lower_expr(idx->bit_msb_expr.get(), ctx, bcpp, biw, bis, 32) && biw > 0) {
                                    uint32_t bwu = static_cast<uint32_t>(bw_val);
                                    out_w = bwu; out_s = false;
                                    std::string lo_expr = idx->is_minus_colon
                                        ? ("((int64_t)(" + bcpp + ") - " + std::to_string(bw_val - 1) + "LL)")
                                        : ("(int64_t)(" + bcpp + ")");
                                    if (mptr->word_width <= 64) {
                                        out_cpp = "([&]() -> uint64_t { int64_t _ib = " + lo_expr + "; return (_ib >= 0 && (uint64_t)_ib + " + std::to_string(bwu) + "ULL <= " + std::to_string(mptr->word_width) + "ULL) ? ((cas_read_mem_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", _has_xz) >> (uint32_t)_ib) & " + mask_str(bwu) + ") : 0ULL; }())";
                                    } else {
                                        out_cpp = "([&]() -> uint64_t { int64_t _ib = " + lo_expr + "; return (_ib >= 0 && (uint64_t)_ib + " + std::to_string(bwu) + "ULL <= " + std::to_string(mptr->word_width) + "ULL) ? cas_read_mem_slice_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", (uint32_t)_ib, " + std::to_string(bwu) + "U, _has_xz) : 0ULL; }())";
                                    }
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
            }
        }
        if (idx->extra_indices.size() == 1 && !idx->is_part_select && !idx->has_bit_select && idx->index_expr) {
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                if (vdm && vdm->dimensions.size() >= 2 &&
                    vdm->dimensions[0].left >= vdm->dimensions[0].right &&
                    vdm->dimensions[1].left >= vdm->dimensions[1].right &&
                    net.width > 0 && net.width <= 2048 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    int64_t d0_sz = vdm->dimensions[0].size();
                    int64_t d1_sz = vdm->dimensions[1].size();
                    uint64_t elem1_w = 1;
                    bool dim_ok = (d0_sz > 0 && d1_sz > 0);
                    for (size_t d = 2; d < vdm->dimensions.size(); ++d) {
                        int64_t sz = vdm->dimensions[d].size();
                        if (sz <= 0) { dim_ok = false; break; }
                        elem1_w *= static_cast<uint64_t>(sz);
                    }
                    if (dim_ok && elem1_w > 0 && elem1_w <= 64) {
                        uint64_t elem0_w = static_cast<uint64_t>(d1_sz) * elem1_w;
                        std::string i0_cpp, i1_cpp;
                        uint32_t i0_w = 0, i1_w = 0;
                        bool i0_s = false, i1_s = false;
                        if (lower_expr(idx->index_expr.get(), ctx, i0_cpp, i0_w, i0_s, 32) && i0_w > 0 &&
                            lower_expr(idx->extra_indices[0].get(), ctx, i1_cpp, i1_w, i1_s, 32) && i1_w > 0) {
                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                            int64_t low0 = vdm->dimensions[0].low();
                            int64_t low1 = vdm->dimensions[1].low();
                            out_w = static_cast<uint32_t>(elem1_w);
                            out_s = false;
                            if (net.width <= 64) {
                                out_cpp = "([&]() -> uint64_t { int64_t _i0 = (int64_t)(" + i0_cpp + ") - (" + std::to_string(low0) + "LL); int64_t _i1 = (int64_t)(" + i1_cpp + ") - (" + std::to_string(low1) + "LL); uint64_t _b = (uint64_t)(_i0 * " + std::to_string(elem0_w) + "LL + _i1 * " + std::to_string(elem1_w) + "LL); return (_i0 >= 0 && _i0 < " + std::to_string(d0_sz) + "LL && _i1 >= 0 && _i1 < " + std::to_string(d1_sz) + "LL && _b + " + std::to_string(elem1_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? (_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> (uint32_t)_b) & " + mask_str(static_cast<uint32_t>(elem1_w)) + ")) : 0ULL; }())";
                            } else {
                                out_cpp = "([&]() -> uint64_t { int64_t _i0 = (int64_t)(" + i0_cpp + ") - (" + std::to_string(low0) + "LL); int64_t _i1 = (int64_t)(" + i1_cpp + ") - (" + std::to_string(low1) + "LL); uint64_t _b = (uint64_t)(_i0 * " + std::to_string(elem0_w) + "LL + _i1 * " + std::to_string(elem1_w) + "LL); return (_i0 >= 0 && _i0 < " + std::to_string(d0_sz) + "LL && _i1 >= 0 && _i1 < " + std::to_string(d1_sz) + "LL && _b + " + std::to_string(elem1_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? cas_read_wide_slice_u64(" + std::to_string(nid) + "U, (uint32_t)_b, " + std::to_string(elem1_w) + "U, _has_xz) : 0ULL; }())";
                            }
                            return true;
                        }
                    }
                }
            }
        }
    }

    if (auto cat = dynamic_cast<ConcatNode*>(node)) {
        if (!cat->has_select && !cat->elements.empty()) {
            struct CatPart { std::string cpp; uint32_t w; };
            std::vector<CatPart> parts;
            uint32_t total_w = 0;
            bool ok = true;
            for (const auto& el : cat->elements) {
                if (auto rep = dynamic_cast<ReplicateNode*>(el.get())) {
                    int64_t cnt = 0;
                    if (eval_const_i64(rep->count_expr.get(), ctx.engine, ctx.scope, cnt, &ctx) && cnt == 0) {
                        continue;
                    }
                }
                std::string ecpp; uint32_t ew = 0; bool es = false;
                if (!lower_expr(el.get(), ctx, ecpp, ew, es, 0) || ew == 0 || total_w + ew > 64) {
                    ok = false; break;
                }
                parts.push_back({ecpp, ew});
                total_w += ew;
            }
            if (ok && total_w > 0 && total_w <= 64) {
                uint32_t shift = total_w;
                std::ostringstream css;
                css << "(";
                for (size_t i = 0; i < parts.size(); ++i) {
                    shift -= parts[i].w;
                    if (i > 0) css << " | ";
                    css << "(((" << parts[i].cpp << ") & " << mask_str(parts[i].w) << ") << " << shift << "U)";
                }
                css << ")";
                out_w = total_w; out_s = false;
                out_cpp = css.str();
                return true;
            }
        }
    }

    if (auto rep = dynamic_cast<ReplicateNode*>(node)) {
        int64_t cnt = 0;
        if (eval_const_i64(rep->count_expr.get(), ctx.engine, ctx.scope, cnt) && cnt > 0 && cnt <= 64) {
            std::string tcpp; uint32_t tw = 0; bool ts = false;
            if (lower_expr(rep->target_expr.get(), ctx, tcpp, tw, ts, 0) && tw > 0 && static_cast<uint64_t>(cnt) * tw <= 64) {
                uint32_t total_w = static_cast<uint32_t>(cnt) * tw;
                uint64_t mul = 0;
                for (int64_t k = 0; k < cnt; ++k) mul |= (1ULL << (k * tw));
                out_w = total_w; out_s = false;
                out_cpp = "((((" + tcpp + ") & " + mask_str(tw) + ") * " + u64_lit(mul) + ") & " + mask_str(total_w) + ")";
                return true;
            }
        }
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(node)) {
        uint32_t tw = 0;
        bool ts = false;
        bool resolved_w = false;
        if (scast->kind == CastKind::SIZE) {
            if (scast->target_width > 0) { tw = scast->target_width; resolved_w = true; }
            else if (scast->size_expr) {
                int64_t sv = 0;
                if (eval_const_i64(scast->size_expr.get(), ctx.engine, ctx.scope, sv) && sv > 0) {
                    tw = static_cast<uint32_t>(sv);
                    resolved_w = true;
                }
            }
        } else if (scast->kind == CastKind::TYPE && !scast->target_type_name.empty()) {
            if (const PackedStructType* st = find_struct(ctx.engine, ctx.scope, scast->target_type_name)) {
                if (st->total_width > 0) { tw = st->total_width; resolved_w = true; }
            }
            if (!resolved_w) {
                std::string cur = ctx.scope;
                while (!cur.empty()) {
                    auto it_s = ctx.engine.simple_types.find(cur + "." + scast->target_type_name);
                    if (it_s != ctx.engine.simple_types.end() && it_s->second.width > 0) { tw = it_s->second.width; ts = it_s->second.is_signed; resolved_w = true; break; }
                    auto it_e = ctx.engine.enum_types.find(cur + "." + scast->target_type_name);
                    if (it_e != ctx.engine.enum_types.end() && it_e->second.width > 0) { tw = it_e->second.width; ts = it_e->second.is_signed; resolved_w = true; break; }
                    auto dot = cur.rfind('.');
                    if (dot == std::string::npos) break;
                    cur = cur.substr(0, dot);
                }
            }
            if (!resolved_w) {
                auto it_s = ctx.engine.simple_types.find(scast->target_type_name);
                if (it_s != ctx.engine.simple_types.end() && it_s->second.width > 0) { tw = it_s->second.width; ts = it_s->second.is_signed; resolved_w = true; }
                auto it_e = ctx.engine.enum_types.find(scast->target_type_name);
                if (!resolved_w && it_e != ctx.engine.enum_types.end() && it_e->second.width > 0) { tw = it_e->second.width; ts = it_e->second.is_signed; resolved_w = true; }
            }
        } else if (scast->kind == CastKind::SIGNED || scast->kind == CastKind::UNSIGNED) {
            std::string ecpp; uint32_t ew = 0; bool es = false;
            if (lower_expr(scast->expr.get(), ctx, ecpp, ew, es, hint_w) && ew > 0 && ew <= 64) {
                out_w = ew;
                out_s = (scast->kind == CastKind::SIGNED);
                out_cpp = "((" + ecpp + ") & " + mask_str(ew) + ")";
                return true;
            }
        }
        if (resolved_w && tw > 0 && tw <= 64) {
            std::string ecpp; uint32_t ew = 0; bool es = false;
            if (lower_expr(scast->expr.get(), ctx, ecpp, ew, es, tw) && ew > 0) {
                out_w = tw;
                out_s = (scast->kind == CastKind::TYPE) ? ts : es;
                if (es && tw > ew && ew < 64) {
                    out_cpp = "cas_sign_extend64(" + ecpp + ", " + std::to_string(ew) + "U, " + std::to_string(tw) + "U)";
                } else {
                    out_cpp = "((" + ecpp + ") & " + mask_str(tw) + ")";
                }
                return true;
            }
            std::vector<std::string> wvec;
            uint32_t ww = 0;
            if (lower_wide_expr(scast->expr.get(), ctx, wvec, ww) && !wvec.empty()) {
                out_w = tw;
                out_s = (scast->kind == CastKind::TYPE) ? ts : false;
                out_cpp = "((" + wvec[0] + ") & " + mask_str(tw) + ")";
                return true;
            }
        }
    }

    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(node)) {
        std::vector<std::string> wvec;
        uint32_t ww = 0;
        if (lower_wide_expr(ucat, ctx, wvec, ww) && ww > 0 && ww <= 64 && !wvec.empty()) {
            out_w = ww;
            out_s = false;
            out_cpp = "((" + wvec[0] + ") & " + mask_str(ww) + ")";
            return true;
        }
        if (hint_w > 0 && hint_w <= 64 && ucat->elements.size() == 1) {
            if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                if (pm->member_name == "default") {
                    uint32_t w = hint_w;
                    if (auto num = dynamic_cast<NumberNode*>(pm->value.get())) {
                        if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                            out_w = w; out_s = false;
                            out_cpp = (num->unbased_char == '1') ? mask_str(w) : "0ULL";
                            return true;
                        }
                    }
                    int64_t cv = 0;
                    if (eval_const_i64(pm->value.get(), ctx.engine, ctx.scope, cv, &ctx) && (cv == 0 || cv == 1)) {
                        out_w = w; out_s = false;
                        out_cpp = cv ? mask_str(w) : "0ULL";
                        return true;
                    }
                    std::string vcpp; uint32_t vw = 0; bool vs = false;
                    if (lower_expr(pm->value.get(), ctx, vcpp, vw, vs, 1) && vw == 1) {
                        out_w = w; out_s = false;
                        out_cpp = "(((" + vcpp + ") & 1ULL) ? " + mask_str(w) + " : 0ULL)";
                        return true;
                    }
                }
            }
        }
    }

    {
        std::string call_fname;
        const std::vector<std::unique_ptr<ExpressionNode>>* call_args = nullptr;
        const std::vector<std::string>* call_arg_names = nullptr;
        if (auto fc = dynamic_cast<FunctionCallNode*>(node)) {
            if ((fc->func_name == "$unsigned" || fc->func_name == "$signed") && fc->args.size() == 1) {
                std::string acpp; uint32_t aw = 0; bool as = false;
                if (lower_expr(fc->args[0].get(), ctx, acpp, aw, as, hint_w) && aw > 0 && aw <= 64) {
                    out_cpp = acpp;
                    out_w = aw;
                    out_s = (fc->func_name == "$signed");
                    return true;
                }
                return false;
            }
            if (fc->func_name == "$bits" || fc->func_name == "$clog2") {
                int64_t cv = 0;
                if (eval_const_i64(fc, ctx.engine, ctx.scope, cv, &ctx) && (fc->func_name != "$bits" || cv > 0)) {
                    out_w = 32; out_s = true;
                    out_cpp = u64_lit(static_cast<uint64_t>(cv));
                    return true;
                }
            }
            if (!fc->func_name.empty() && fc->func_name[0] != '$') {
                call_fname = fc->func_name;
                call_args = &fc->args;
                call_arg_names = &fc->arg_names;
            }
        } else if (auto smc = dynamic_cast<StaticMethodCallNode*>(node)) {
            if (!smc->class_type_name.empty() && !smc->method_name.empty()) {
                call_fname = smc->class_type_name + "::" + smc->method_name;
                call_args = &smc->args;
                call_arg_names = &smc->arg_names;
            }
        }
        if (!call_fname.empty() && call_args && call_args->size() == 2 &&
            (call_fname == "config_pkg::is_inside_execute_regions" || call_fname == "is_inside_execute_regions" ||
             call_fname == "config_pkg::is_inside_nonidempotent_regions" || call_fname == "is_inside_nonidempotent_regions" ||
             call_fname == "config_pkg::is_inside_cacheable_regions" || call_fname == "is_inside_cacheable_regions")) {
            const PackedStructType* cfg_st = find_struct(ctx.engine, "config_pkg", "cva6_cfg_t");
            if (cfg_st) {
                LogicVal cfg_v = ctx.engine.evaluator.get_expr_eval().eval((*call_args)[0].get(), ctx.scope);
                if (!cfg_v.is_real && !cfg_v.is_string && !cfg_v.is_unpacked && cfg_v.width == cfg_st->total_width) {
                    const char* nr_field = nullptr;
                    const char* base_field = nullptr;
                    const char* len_field = nullptr;
                    bool empty_ret_one = false;
                    if (call_fname.find("execute") != std::string::npos) {
                        nr_field = "NrExecuteRegionRules";
                        base_field = "ExecuteRegionAddrBase";
                        len_field = "ExecuteRegionLength";
                        empty_ret_one = true;
                    } else if (call_fname.find("nonidempotent") != std::string::npos) {
                        nr_field = "NrNonIdempotentRules";
                        base_field = "NonIdempotentAddrBase";
                        len_field = "NonIdempotentLength";
                    } else {
                        nr_field = "NrCachedRegionRules";
                        base_field = "CachedRegionAddrBase";
                        len_field = "CachedRegionLength";
                    }
                    const StructMember* sm_nr = cfg_st->get_member(nr_field);
                    const StructMember* sm_base = cfg_st->get_member(base_field);
                    const StructMember* sm_len = cfg_st->get_member(len_field);
                    auto extract_cfg_u64 = [&](uint32_t off, uint32_t w, bool& ok_2s) -> uint64_t {
                        uint64_t a = 0, b = 0;
                        if (cfg_v.width <= 64) {
                            uint64_t m = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
                            a = (cfg_v.aval >> off) & m;
                            b = (cfg_v.bval >> off) & m;
                        } else {
                            uint32_t wi = off >> 6U, bo = off & 63U;
                            if (wi < cfg_v.wide_aval.size() && wi < cfg_v.wide_bval.size()) {
                                a = cfg_v.wide_aval[wi] >> bo;
                                b = cfg_v.wide_bval[wi] >> bo;
                                if (bo + w > 64U && wi + 1U < cfg_v.wide_aval.size() && wi + 1U < cfg_v.wide_bval.size()) {
                                    a |= (cfg_v.wide_aval[wi + 1U] << (64U - bo));
                                    b |= (cfg_v.wide_bval[wi + 1U] << (64U - bo));
                                }
                                uint64_t m = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
                                a &= m; b &= m;
                            } else {
                                ok_2s = false;
                            }
                        }
                        if (b != 0ULL) ok_2s = false;
                        return a;
                    };
                    if (sm_nr && sm_base && sm_len && sm_nr->width <= 64) {
                        bool ok_2s = true;
                        uint64_t n_rules = extract_cfg_u64(sm_nr->offset, sm_nr->width, ok_2s);
                        if (ok_2s && n_rules * 64ULL <= sm_base->width && n_rules * 64ULL <= sm_len->width) {
                            std::vector<std::pair<uint64_t, uint64_t>> rules;
                            rules.reserve(static_cast<size_t>(n_rules));
                            for (uint64_t k = 0; k < n_rules; ++k) {
                                uint64_t b_k = extract_cfg_u64(sm_base->offset + static_cast<uint32_t>(k * 64ULL), 64U, ok_2s);
                                uint64_t l_k = extract_cfg_u64(sm_len->offset + static_cast<uint32_t>(k * 64ULL), 64U, ok_2s);
                                if (!ok_2s) break;
                                rules.push_back({b_k, l_k});
                            }
                            if (ok_2s) {
                                std::string acpp; uint32_t aw = 0; bool as = false;
                                if (lower_expr((*call_args)[1].get(), ctx, acpp, aw, as, 64)) {
                                    out_w = 1;
                                    out_s = false;
                                    if (rules.empty()) {
                                        out_cpp = std::string("((") + acpp + "), " + (empty_ret_one ? "1ULL)" : "0ULL)");
                                    } else {
                                        std::ostringstream rss;
                                        rss << "([&]() -> uint64_t { uint64_t _a = (" << acpp << "); return (";
                                        for (size_t k = 0; k < rules.size(); ++k) {
                                            if (k > 0) rss << " || ";
                                            rss << "((_a >= " << u64_lit(rules[k].first) << ") && ((__uint128_t)_a < ((__uint128_t)"
                                                << u64_lit(rules[k].first) << " + (__uint128_t)" << u64_lit(rules[k].second) << ")))";
                                        }
                                        rss << ") ? 1ULL : 0ULL; }())";
                                        out_cpp = rss.str();
                                    }
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (!call_fname.empty() && call_args && ctx.func_depth < 8) {
            FunctionNode* target_fn = nullptr;
            std::string target_fn_key;
            auto try_fn = [&](const std::string& k) {
                auto it = ctx.engine.function_map.find(k);
                if (it != ctx.engine.function_map.end() && it->second) {
                    target_fn = it->second;
                    target_fn_key = k;
                    return true;
                }
                return false;
            };
            if (!ctx.pkg_prefix.empty()) try_fn(ctx.pkg_prefix + "::" + call_fname);
            if (!target_fn && ctx.bp) {
                for (const auto& kv : ctx.bp->active_explicit_imports) {
                    if (kv.first == call_fname && try_fn(kv.second.first + "::" + kv.second.second)) break;
                }
                if (!target_fn) {
                    for (const auto& pkg : ctx.bp->active_wildcard_imports) {
                        if (try_fn(pkg + "::" + call_fname)) break;
                    }
                }
            }
            if (!target_fn && call_fname.rfind("$unit::", 0) == 0) {
                auto cu_it = ctx.engine.scope_cu_id.find(ctx.scope);
                size_t cu_id = (cu_it != ctx.engine.scope_cu_id.end()) ? cu_it->second : 0;
                try_fn("$unit_" + std::to_string(cu_id) + "::" + call_fname.substr(7));
            }
            if (!target_fn && !ctx.scope.empty()) try_fn(ctx.scope + "." + call_fname);
            if (!target_fn) {
                auto cu_it = ctx.engine.scope_cu_id.find(ctx.scope);
                size_t cu_id = (cu_it != ctx.engine.scope_cu_id.end()) ? cu_it->second : 0;
                try_fn("$unit_" + std::to_string(cu_id) + "::" + call_fname);
            }
            if (!target_fn && call_fname.find('.') == std::string::npos) {
                std::string up_s = ctx.scope;
                while (up_s.find('.') != std::string::npos) {
                    up_s = up_s.substr(0, up_s.rfind('.'));
                    if (try_fn(up_s + "." + call_fname)) break;
                }
            }
            if (!target_fn) try_fn(call_fname);
            if (!target_fn && ctx.bp) {
                for (const auto& kv : ctx.bp->module_explicit_imports) {
                    if (kv.first == call_fname && try_fn(kv.second.first + "::" + kv.second.second)) break;
                }
                if (!target_fn) {
                    for (const auto& pkg : ctx.bp->module_wildcard_imports) {
                        if (try_fn(pkg + "::" + call_fname)) break;
                    }
                }
            }
            if (!target_fn && call_fname.find("::") == std::string::npos && call_fname.find('.') == std::string::npos) {
                std::string suffix = "::" + call_fname;
                FunctionNode* uniq_fn = nullptr;
                std::string uniq_key;
                int hits = 0;
                for (const auto& kv : ctx.engine.function_map) {
                    if (kv.first.size() > suffix.size() &&
                        kv.first.compare(kv.first.size() - suffix.size(), suffix.size(), suffix) == 0 &&
                        kv.second) {
                        uniq_fn = kv.second;
                        uniq_key = kv.first;
                        hits++;
                        if (hits > 1) break;
                    }
                }
                if (hits == 1) {
                    target_fn = uniq_fn;
                    target_fn_key = uniq_key;
                }
            }
            if (target_fn && target_fn->has_body && !target_fn->is_extern &&
                target_fn->return_type_name != "real" && target_fn->return_type_name != "shortreal" &&
                target_fn->return_type_name != "string") {
                std::string fn_param_scope = target_fn->scope;
                if (fn_param_scope.empty()) {
                    auto col_p = target_fn_key.rfind("::");
                    auto dot_p = target_fn_key.rfind('.');
                    if (col_p != std::string::npos) fn_param_scope = target_fn_key.substr(0, col_p);
                    else if (dot_p != std::string::npos) fn_param_scope = target_fn_key.substr(0, dot_p);
                    else fn_param_scope = ctx.scope;
                }
                uint32_t ret_w = target_fn->return_width;
                if (ret_w == 0 && target_fn->return_msb_expr && target_fn->return_lsb_expr) {
                    int64_t msb_v = 0, lsb_v = 0;
                    if (eval_const_i64(target_fn->return_msb_expr.get(), ctx.engine, fn_param_scope, msb_v) &&
                        eval_const_i64(target_fn->return_lsb_expr.get(), ctx.engine, fn_param_scope, lsb_v)) {
                        ret_w = static_cast<uint32_t>(std::abs(msb_v - lsb_v) + 1);
                    }
                }
                if (ret_w > 0 && ret_w <= 64) {
                    bool args_ok = (call_args->size() <= target_fn->inputs.size());
                    std::vector<ExpressionNode*> bound_exprs(target_fn->inputs.size(), nullptr);
                    if (args_ok) {
                        for (size_t i = 0; i < call_args->size(); ++i) {
                            size_t pidx = i;
                            if (call_arg_names && i < call_arg_names->size() && !(*call_arg_names)[i].empty()) {
                                pidx = target_fn->inputs.size();
                                for (size_t j = 0; j < target_fn->inputs.size(); ++j) {
                                    if (target_fn->inputs[j].name == (*call_arg_names)[i]) { pidx = j; break; }
                                }
                            }
                            if (pidx >= target_fn->inputs.size() || bound_exprs[pidx] != nullptr) { args_ok = false; break; }
                            bound_exprs[pidx] = (*call_args)[i].get();
                        }
                    }
                    std::vector<std::string> arg_cpps;
                    std::vector<uint32_t> arg_ws;
                    if (args_ok) {
                        for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
                            const auto& p = target_fn->inputs[i];
                            if ((!p.direction.empty() && p.direction != "input") ||
                                p.is_array || p.is_queue || p.is_dynamic_array || p.is_associative_array ||
                                p.is_class_handle || p.is_interface || p.is_chandle || p.is_open_array ||
                                !p.unpacked_dimensions.empty() || !p.packed_dimensions.empty() ||
                                ((p.msb_expr || p.lsb_expr) && !p.type_name.empty() &&
                                 p.type_name != "logic" && p.type_name != "bit" && p.type_name != "reg") ||
                                p.type_name == "real" || p.type_name == "shortreal" || p.type_name == "string") {
                                args_ok = false; break;
                            }
                            uint32_t pw = p.width;
                            if (pw == 0 && !p.msb_expr && !p.lsb_expr) {
                                if (p.type_name.empty() || p.type_name == "logic" || p.type_name == "bit" || p.type_name == "reg") {
                                    pw = 1;
                                } else {
                                    if (const PackedStructType* pst = find_struct(ctx.engine, target_fn->scope, p.type_name)) {
                                        pw = pst->total_width;
                                    } else {
                                        auto it_e = ctx.engine.enum_types.find(p.type_name);
                                        if (it_e == ctx.engine.enum_types.end() && !target_fn->scope.empty()) {
                                            it_e = ctx.engine.enum_types.find(target_fn->scope + "." + p.type_name);
                                        }
                                        if (it_e != ctx.engine.enum_types.end()) pw = it_e->second.width;
                                    }
                                }
                            }
                            if (pw == 0 && p.msb_expr && p.lsb_expr) {
                                int64_t msb_v = 0, lsb_v = 0;
                                if (eval_const_i64(p.msb_expr.get(), ctx.engine, fn_param_scope, msb_v) &&
                                    eval_const_i64(p.lsb_expr.get(), ctx.engine, fn_param_scope, lsb_v)) {
                                    pw = static_cast<uint32_t>(std::abs(msb_v - lsb_v) + 1);
                                }
                            }
                            if (pw == 0 || pw > 64) { args_ok = false; break; }
                            ExpressionNode* ae = bound_exprs[i] ? bound_exprs[i] : p.default_value.get();
                            if (!ae) { args_ok = false; break; }
                            std::string acpp; uint32_t aw = 0; bool as = false;
                            if (!lower_expr(ae, ctx, acpp, aw, as, pw)) { args_ok = false; break; }
                            arg_cpps.push_back("((" + acpp + ") & " + mask_str(pw) + ")");
                            arg_ws.push_back(pw);
                        }
                    }
                    if (args_ok) {
                        auto col_pos = target_fn_key.rfind("::");
                        std::string fscope = ctx.scope;
                        if (col_pos != std::string::npos) {
                            fscope = target_fn->scope.empty() ? target_fn_key.substr(0, col_pos) : target_fn->scope;
                        } else {
                            auto dot_pos = target_fn_key.rfind('.');
                            if (dot_pos != std::string::npos) fscope = target_fn_key.substr(0, dot_pos);
                            else if (!target_fn->scope.empty()) fscope = target_fn->scope;
                        }
                        LowerCtx fctx{ctx.engine, fscope, ctx.out_exprs, ctx.out_stmts, ctx.out_scopes};
                        fctx.bp = (fscope == ctx.scope) ? ctx.bp : nullptr;
                        fctx.func_depth = ctx.func_depth + 1;
                        fctx.in_func = true;
                        fctx.func_ret_w = ret_w;
                        fctx.for_fixpoint = ctx.for_fixpoint;
                        if (col_pos != std::string::npos) fctx.pkg_prefix = target_fn_key.substr(0, col_pos);
                        else if (target_fn->scope == "aes_pkg" || target_fn->scope.rfind("aes_pkg.", 0) == 0) fctx.pkg_prefix = "aes_pkg";
                        fctx.locals[target_fn->name] = {"_fn_ret", ret_w, target_fn->return_signed, target_fn->return_type_name};
                        for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
                            fctx.locals[target_fn->inputs[i].name] = {"_farg_" + std::to_string(i), arg_ws[i], target_fn->inputs[i].is_signed, target_fn->inputs[i].type_name};
                        }
                        std::ostringstream fn_ss;
                        bool body_ok = true;
                        for (const auto& s : target_fn->get_body()) {
                            if (!lower_stmt(s.get(), fctx, fn_ss, 1)) { body_ok = false; break; }
                        }
                        if (body_ok && !fctx.has_unlowered_stmt && fctx.write_nids.empty() && !fctx.has_mem_writes) {
                            std::string fn_body = fn_ss.str();
                            if (fn_body.find("_cas_rt.exec_stmt") == std::string::npos &&
                                fn_body.find("cas_ast_leaf_u64(") == std::string::npos &&
                                fn_body.find("_cas_rt.") == std::string::npos) {
                                size_t pos = 0;
                                const std::string old_ret = "if (_has_xz) return false;";
                                const std::string new_ret = "if (_has_xz) { _fn_xz = true; return 0ULL; }";
                                while ((pos = fn_body.find(old_ret, pos)) != std::string::npos) {
                                    fn_body.replace(pos, old_ret.size(), new_ret);
                                    pos += new_ret.size();
                                }
                                for (uint32_t rn : fctx.read_nids) ctx.read_nids.push_back(rn);
                                std::ostringstream lam;
                                lam << "([&](bool& _fn_xz";
                                for (size_t i = 0; i < arg_ws.size(); ++i) lam << ", uint64_t _farg_" << i;
                                lam << ") -> uint64_t { uint64_t _fn_ret = 0ULL;\n" << fn_body
                                    << "  return _fn_ret & " << mask_str(ret_w) << ";\n}(_has_xz";
                                for (const auto& ac : arg_cpps) lam << ", " << ac;
                                lam << "))";
                                out_w = ret_w;
                                out_s = target_fn->return_signed;
                                out_cpp = lam.str();
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (auto ins = dynamic_cast<InsideNode*>(node)) {
        if (ins->target && !ins->ranges.empty()) {
            std::string tcpp; uint32_t tw = 0; bool ts = false;
            if (lower_expr(ins->target.get(), ctx, tcpp, tw, ts, 0) && tw > 0 && tw <= 64) {
                std::vector<std::string> clauses;
                bool ok = true;
                for (const auto& r : ins->ranges) {
                    if (!r.low) { ok = false; break; }
                    if (r.high) {
                        std::string lcpp, hcpp; uint32_t lw = 0, hw = 0; bool ls = false, hs = false;
                        if (!lower_expr(r.low.get(), ctx, lcpp, lw, ls, tw) || lw == 0 || lw > 64 ||
                            !lower_expr(r.high.get(), ctx, hcpp, hw, hs, tw) || hw == 0 || hw > 64) {
                            ok = false; break;
                        }
                        if (ts && ls && hs) {
                            std::string ts_e = (tw < 64) ? ("cas_sign_extend64(_t, " + std::to_string(tw) + "U, 64U)") : "_t";
                            std::string ls_e = (lw < 64) ? ("cas_sign_extend64((uint64_t)(" + lcpp + "), " + std::to_string(lw) + "U, 64U)") : ("(" + lcpp + ")");
                            std::string hs_e = (hw < 64) ? ("cas_sign_extend64((uint64_t)(" + hcpp + "), " + std::to_string(hw) + "U, 64U)") : ("(" + hcpp + ")");
                            clauses.push_back("(([&]() -> bool { int64_t _ts = (int64_t)" + ts_e + ", _ls = (int64_t)" + ls_e + ", _hs = (int64_t)" + hs_e + "; return (_ls <= _ts && _ts <= _hs) || (_hs <= _ts && _ts <= _ls); }()))");
                        } else {
                            clauses.push_back("(([&]() -> bool { uint64_t _lu = ((" + lcpp + ") & " + mask_str(lw) + "), _hu = ((" + hcpp + ") & " + mask_str(hw) + "); return (_lu <= _t && _t <= _hu) || (_hu <= _t && _t <= _lu); }()))");
                        }
                    } else {
                        if (auto num = dynamic_cast<NumberNode*>(r.low.get())) {
                            if (!num->is_real && !num->is_unbased && num->wide_aval.empty() && num->width > 0 && num->width <= 64 && num->bval != 0) {
                                uint64_t care = (~num->bval) & ((tw >= 64) ? ~0ULL : ((1ULL << tw) - 1ULL));
                                uint64_t val = num->aval & care;
                                clauses.push_back("((_t & " + u64_lit(care) + ") == " + u64_lit(val) + ")");
                                continue;
                            }
                        }
                        std::string vcpp; uint32_t vw = 0; bool vs = false;
                        if (!lower_expr(r.low.get(), ctx, vcpp, vw, vs, tw) || vw == 0 || vw > 64) { ok = false; break; }
                        uint32_t cw = std::max(tw, vw);
                        clauses.push_back("((_t & " + mask_str(cw) + ") == ((" + vcpp + ") & " + mask_str(cw) + "))");
                    }
                }
                if (ok && !clauses.empty()) {
                    out_w = 1;
                    out_s = false;
                    std::ostringstream oss;
                    oss << "([&]() -> uint64_t { uint64_t _t = ((" << tcpp << ") & " << mask_str(tw) << "); return (";
                    for (size_t i = 0; i < clauses.size(); ++i) {
                        if (i > 0) oss << " || ";
                        oss << clauses[i];
                    }
                    oss << ") ? 1ULL : 0ULL; }())";
                    out_cpp = oss.str();
                    return true;
                }
            }
        }
    }

    // Leaf AST fallback for any complex sub-expression (CVA6Cfg.*, FunctionCallNode, StaticCast, etc.)
    if (!ctx.locals.empty() || !ctx.const_locals.empty()) return false;
    uint32_t ei = ctx.reg_expr(node);
    uint32_t si = ctx.reg_scope(ctx.scope);
    out_w = 0;
    out_s = false;
    out_cpp = "cas_ast_leaf_u64(_eng, " + std::to_string(ei) + "U, " + std::to_string(si) + "U, _has_xz)";
    return true;
}

bool AstNativeCodeGen::lower_wide_expr(
    ExpressionNode* node,
    LowerCtx& ctx,
    std::vector<std::string>& out_words,
    uint32_t& out_w
) {
    out_words.clear();
    out_w = 0;
    if (!node) return false;
    if (auto un = dynamic_cast<UnaryOpNode*>(node)) {
        if (un->op == "~") {
            std::vector<std::string> wvec;
            uint32_t ww = 0;
            if (lower_wide_expr(un->operand.get(), ctx, wvec, ww) && ww > 0 && ww <= 2048) {
                for (size_t k = 0; k < wvec.size(); ++k) {
                    uint32_t cw = (k + 1 == wvec.size() && (ww & 63U) != 0) ? (ww & 63U) : 64U;
                    out_words.push_back("(~(" + wvec[k] + ") & " + mask_str(cw) + ")");
                }
                out_w = ww;
                return true;
            }
        }
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(node)) {
        if (bin->op == "&" || bin->op == "|" || bin->op == "^") {
            std::vector<std::string> lw_vec, rw_vec;
            uint32_t lw_tot = 0, rw_tot = 0;
            if (lower_wide_expr(bin->lhs.get(), ctx, lw_vec, lw_tot) &&
                lower_wide_expr(bin->rhs.get(), ctx, rw_vec, rw_tot) &&
                !lw_vec.empty() && !rw_vec.empty()) {
                uint32_t tot = std::max(lw_tot, rw_tot);
                size_t nw = (tot + 63U) / 64U;
                for (size_t k = 0; k < nw; ++k) {
                    std::string lterm = (k < lw_vec.size()) ? lw_vec[k] : "0ULL";
                    std::string rterm = (k < rw_vec.size()) ? rw_vec[k] : "0ULL";
                    uint32_t cw = (k + 1 == nw && (tot & 63U) != 0) ? (tot & 63U) : 64U;
                    out_words.push_back("(((" + lterm + ") " + bin->op + " (" + rterm + ")) & " + mask_str(cw) + ")");
                }
                out_w = tot;
                return true;
            }
        }
    }
    if (auto cat = dynamic_cast<ConcatNode*>(node)) {
        if (cat->elements.empty()) return false;
        struct WidePart { std::vector<std::string> words; uint32_t w; };
        std::vector<WidePart> parts;
        uint32_t total_w = 0;
        for (const auto& el : cat->elements) {
            if (auto rep = dynamic_cast<ReplicateNode*>(el.get())) {
                int64_t cnt = 0;
                if (eval_const_i64(rep->count_expr.get(), ctx.engine, ctx.scope, cnt, &ctx) && cnt == 0) {
                    continue;
                }
            }
            std::vector<std::string> pw;
            uint32_t w = 0;
            if (!lower_wide_expr(el.get(), ctx, pw, w) || w == 0 || total_w + w > 2048) return false;
            parts.push_back({std::move(pw), w});
            total_w += w;
        }
        if (total_w == 0 || total_w > 2048) return false;
        size_t nw = (total_w + 63U) / 64U;
        out_words.assign(nw, "0ULL");
        uint32_t bit_pos = total_w;
        for (const auto& p : parts) {
            bit_pos -= p.w;
            uint32_t rem = p.w;
            uint32_t src_bit = 0;
            uint32_t dst_bit = bit_pos;
            while (rem > 0) {
                uint32_t sw = src_bit >> 6U;
                uint32_t sb = src_bit & 63U;
                uint32_t dw = dst_bit >> 6U;
                uint32_t db = dst_bit & 63U;
                uint32_t chunk = std::min({rem, 64U - sb, 64U - db});
                std::string piece = "(((" + p.words[sw] + ") >> " + std::to_string(sb) + "U) & " + mask_str(chunk) + ")";
                if (db > 0) piece = "(" + piece + " << " + std::to_string(db) + "U)";
                if (out_words[dw] == "0ULL") out_words[dw] = piece;
                else out_words[dw] = "(" + out_words[dw] + " | " + piece + ")";
                rem -= chunk;
                src_bit += chunk;
                dst_bit += chunk;
            }
        }
        out_w = total_w;
        return true;
    }
    if (auto tern = dynamic_cast<TernaryOpNode*>(node)) {
        int64_t cond_c = 0;
        if (eval_const_i64(tern->condition.get(), ctx.engine, ctx.scope, cond_c, &ctx)) {
            ExpressionNode* taken = (cond_c != 0) ? tern->true_expr.get() : tern->false_expr.get();
            return lower_wide_expr(taken, ctx, out_words, out_w);
        }
        std::string c_cpp;
        uint32_t cw = 0; bool cs = false;
        std::vector<std::string> t_words, f_words;
        uint32_t tw = 0, fw = 0;
        if (lower_expr(tern->condition.get(), ctx, c_cpp, cw, cs, 0) &&
            lower_wide_expr(tern->true_expr.get(), ctx, t_words, tw) &&
            lower_wide_expr(tern->false_expr.get(), ctx, f_words, fw) &&
            tw > 0 && fw > 0) {
            uint32_t tot = std::max(tw, fw);
            if (tot <= 2048) {
                size_t nw = (tot + 63U) / 64U;
                for (size_t k = 0; k < nw; ++k) {
                    std::string tterm = (k < t_words.size()) ? t_words[k] : "0ULL";
                    std::string fterm = (k < f_words.size()) ? f_words[k] : "0ULL";
                    uint32_t cw_k = (k + 1 == nw && (tot & 63U) != 0) ? (tot & 63U) : 64U;
                    out_words.push_back("(((" + c_cpp + " != 0ULL) ? (" + tterm + ") : (" + fterm + ")) & " + mask_str(cw_k) + ")");
                }
                out_w = tot;
                return true;
            }
        }
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(node)) {
        if (!ma->index_expr && !ma->has_member_select) {
            size_t flat_nid = ctx.engine.get_net_id(ctx.scope, ma->var_name + "." + ma->member_name);
            if (flat_nid != (size_t)-1 && flat_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(flat_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 64 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    size_t nw = (net.width + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                        out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                    }
                    out_w = net.width;
                    return true;
                }
            }
        }
        size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(ma->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, ma->var_name);
        if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width > 64 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                if (resolve_member_on_net(ctx.engine, ctx.scope, ma->var_name, net.type_name, net.width,
                                          ma->member_name, ma->index_expr.get(), ma->has_member_select,
                                          ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                          ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                          m_off, m_w, m_s, &ctx) && m_w > 64 && m_w <= 2048) {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    size_t nw = (m_w + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                        out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(m_off + k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                    }
                    out_w = m_w;
                    return true;
                }
            }
        }
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(node)) {
        if (idx->extra_indices.empty() && !ctx.locals.count(idx->name)) {
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 64 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                    ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get());
                    ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                    if (!idx->is_part_select && !idx->has_bit_select && msb_e && vdm && vdm->dimensions.size() == 1) {
                        int64_t sz0 = vdm->dimensions[0].size();
                        int64_t iv = 0;
                        if (sz0 > 0 && net.width > static_cast<uint64_t>(sz0) && net.width % static_cast<uint64_t>(sz0) == 0 &&
                            eval_const_i64(msb_e, ctx.engine, ctx.scope, iv, &ctx)) {
                            uint32_t elem_w = static_cast<uint32_t>(net.width / static_cast<uint64_t>(sz0));
                            int64_t rel = (vdm->dimensions[0].left >= vdm->dimensions[0].right) ? (iv - vdm->dimensions[0].low()) : (vdm->dimensions[0].high() - iv);
                            if (elem_w > 64 && elem_w <= 2048 && rel >= 0 && rel < sz0) {
                                uint32_t flsb = static_cast<uint32_t>(rel) * elem_w;
                                if (flsb + elem_w <= net.width) {
                                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                    size_t nw = (elem_w + 63U) / 64U;
                                    for (size_t k = 0; k < nw; ++k) {
                                        uint32_t cw = (k + 1 == nw && (elem_w & 63U) != 0) ? (elem_w & 63U) : 64U;
                                        out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(flsb + k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                                    }
                                    out_w = elem_w;
                                    return true;
                                }
                            }
                        }
                    }
                    uint32_t slsb = 0, sw = 0;
                    if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                            vdm, net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0) {
                        uint32_t in_off = 0, in_w = sw;
                        bool inner_ok = !idx->has_bit_select;
                        if (idx->has_bit_select && idx->bit_msb_expr) {
                            VariableDimMetadata sub_vdm;
                            const VariableDimMetadata* sv = nullptr;
                            if (vdm && vdm->dimensions.size() >= 2) {
                                sub_vdm.dimensions.assign(vdm->dimensions.begin() + 1, vdm->dimensions.end());
                                sv = &sub_vdm;
                            }
                            inner_ok = resolve_const_slice(idx->bit_msb_expr.get(), idx->bit_lsb_expr.get(),
                                                           idx->bit_lsb_expr != nullptr, idx->is_plus_colon, idx->is_minus_colon,
                                                           sv, sw, ctx.engine, ctx.scope, in_off, in_w, &ctx);
                        }
                        if (inner_ok && in_w > 64 && in_w <= 2048 && slsb + in_off + in_w <= net.width) {
                            uint32_t flsb = slsb + in_off;
                            ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                            size_t nw = (in_w + 63U) / 64U;
                            for (size_t k = 0; k < nw; ++k) {
                                uint32_t cw = (k + 1 == nw && (in_w & 63U) != 0) ? (in_w & 63U) : 64U;
                                out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(flsb + k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                            }
                            out_w = in_w;
                            return true;
                        }
                    }
                    if (!idx->has_bit_select && !idx->is_part_select && idx->index_expr && (!vdm || vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right)) {
                        uint64_t elem_w = 1;
                        bool dim_ok = true;
                        if (vdm && vdm->dimensions.size() > 1) {
                            for (size_t d = 1; d < vdm->dimensions.size(); ++d) {
                                int64_t sz = vdm->dimensions[d].size();
                                if (sz <= 0) { dim_ok = false; break; }
                                elem_w *= static_cast<uint64_t>(sz);
                            }
                        } else if (vdm && vdm->dimensions.size() == 1) {
                            int64_t sz0 = vdm->dimensions[0].size();
                            if (sz0 > 0 && net.width >= static_cast<uint64_t>(sz0) && net.width % static_cast<uint64_t>(sz0) == 0) {
                                elem_w = net.width / static_cast<uint64_t>(sz0);
                            }
                        }
                        if (dim_ok && elem_w > 64 && elem_w <= 2048) {
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            if (lower_expr(idx->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                                ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                                size_t nw = (elem_w + 63ULL) / 64ULL;
                                for (size_t k = 0; k < nw; ++k) {
                                    uint32_t cw = (k + 1 == nw && (elem_w & 63ULL) != 0) ? static_cast<uint32_t>(elem_w & 63ULL) : 64U;
                                    out_words.push_back("([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL); return (_i >= 0 && _b + " + std::to_string(elem_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? cas_read_wide_slice_u64(" + std::to_string(nid) + "U, (uint32_t)(_b + " + std::to_string(k * 64ULL) + "ULL), " + std::to_string(cw) + "U, _has_xz) : 0ULL; }())");
                                }
                                out_w = static_cast<uint32_t>(elem_w);
                                return true;
                            }
                        }
                    }
                }
            } else if (!ctx.for_fixpoint && !idx->is_part_select && !idx->has_bit_select) {
                if (ExpressionNode* mem_idx_e = idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get()) {
                    std::string scoped_mem;
                    if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, idx->name, scoped_mem)) {
                        if (!mptr->is_real && mptr->word_width > 64 && mptr->word_width <= 2048) {
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            if (lower_expr(mem_idx_e, ctx, icpp, iw, is, 32) && iw > 0) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                std::string idx_i64 = (is && iw < 64)
                                    ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                    : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                                size_t nw = (mptr->word_width + 63U) / 64U;
                                for (size_t k = 0; k < nw; ++k) {
                                    uint32_t cw = (k + 1 == nw && (mptr->word_width & 63U) != 0) ? (mptr->word_width & 63U) : 64U;
                                    out_words.push_back("(cas_read_mem_word(" + std::to_string(mi) + "U, " + idx_i64 + ", " + std::to_string(k) + "U, _has_xz) & " + mask_str(cw) + ")");
                                }
                                out_w = mptr->word_width;
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(node)) {
        std::string eff_var = ma->var_name;
        std::string eff_mem = ma->member_name;
        size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(ma->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, eff_var);
        if (raw_nid == (size_t)-1) {
            auto dot_p = eff_var.find('.');
            if (dot_p != std::string::npos) {
                std::string base_var = eff_var.substr(0, dot_p);
                std::string sub_mem = eff_var.substr(dot_p + 1);
                size_t base_nid = ctx.engine.get_net_id(ctx.scope, base_var);
                if (base_nid != (size_t)-1) {
                    raw_nid = base_nid;
                    eff_var = base_var;
                    eff_mem = sub_mem + "." + eff_mem;
                }
            }
        }
        if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                if (resolve_member_on_net(ctx.engine, ctx.scope, eff_var, net.type_name, net.width,
                                          eff_mem, ma->index_expr.get(), ma->has_member_select,
                                          ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                          ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                          m_off, m_w, m_s, &ctx) && m_w > 64 && m_w <= 2048) {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                    size_t nw = (m_w + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                        if (net.width <= 64) {
                            out_words.push_back("((cas_read_net_u64(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U, _has_xz) >> " + std::to_string(m_off + k * 64U) + "U) & " + mask_str(cw) + ")");
                        } else {
                            out_words.push_back(std::string(fn) + std::to_string(nid) + "U, " + std::to_string(m_off + k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                        }
                    }
                    out_w = m_w;
                    return true;
                }
            }
        }
    }
    if (auto id = dynamic_cast<IdentifierNode*>(node)) {
        if (!ctx.locals.count(id->name)) {
            size_t raw_nid = (id->is_bound && id->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(id->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, id->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 64 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    size_t nw = (net.width + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                        out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
                    }
                    out_w = net.width;
                    return true;
                }
            }
        }
    }
    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(node)) {
        const PackedStructType* st = ctx.engine.evaluator.get_expr_eval().infer_struct_for_pattern(ucat, ctx.scope);
        if (st && st->total_width > 0 && st->total_width <= 2048) {
            uint32_t tot_w = st->total_width;
            size_t nw = (tot_w + 63U) / 64U;
            std::vector<std::string> words(nw, "");
            uint64_t def_bits = 0ULL;
            bool has_def = false;
            bool ok = true;
            for (const auto& elem : ucat->elements) {
                auto pm = dynamic_cast<PatternMemberNode*>(elem.get());
                if (!pm) { ok = false; break; }
                if (pm->member_name == "default") {
                    if (auto num = dynamic_cast<NumberNode*>(pm->value.get())) {
                        if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                            def_bits = (num->unbased_char == '1') ? ~0ULL : 0ULL;
                            has_def = true;
                            continue;
                        }
                    }
                    int64_t cv = 0;
                    if (eval_const_i64(pm->value.get(), ctx.engine, ctx.scope, cv, &ctx) && cv == 0) {
                        def_bits = 0ULL;
                        has_def = true;
                        continue;
                    }
                    ok = false;
                    break;
                }
            }
            if (ok) {
                std::vector<uint64_t> const_words(nw, def_bits);
                if (has_def && def_bits != 0ULL) {
                    uint32_t rem = tot_w & 63U;
                    if (rem != 0U) const_words.back() &= ((1ULL << rem) - 1ULL);
                }
                std::vector<uint8_t> covered(tot_w, has_def ? 1 : 0);
                for (const auto& elem : ucat->elements) {
                    auto pm = dynamic_cast<PatternMemberNode*>(elem.get());
                    if (pm->member_name == "default") continue;
                    if (pm->member_name.empty()) { ok = false; break; }
                    const StructMember* sm = st->get_member(pm->member_name);
                    if (!sm || sm->width == 0 || sm->offset + sm->width > tot_w) { ok = false; break; }
                    for (uint32_t b = 0; b < sm->width; ++b) {
                        covered[sm->offset + b] = 1;
                    }
                    if (sm->width <= 64) {
                        std::string vcpp; uint32_t vw = 0; bool vs = false;
                        if (!lower_expr(pm->value.get(), ctx, vcpp, vw, vs, sm->width)) {
                            ok = false; break;
                        }
                        std::string mexpr = "((" + vcpp + ") & " + mask_str(sm->width) + ")";
                        uint32_t wi = sm->offset >> 6U;
                        uint32_t bo = sm->offset & 63U;
                        std::string term0 = (bo == 0) ? mexpr : ("(" + mexpr + " << " + std::to_string(bo) + "U)");
                        words[wi] = words[wi].empty() ? term0 : ("(" + words[wi] + " | " + term0 + ")");
                        if (bo + sm->width > 64U && wi + 1U < nw) {
                            std::string term1 = "(" + mexpr + " >> " + std::to_string(64U - bo) + "U)";
                            words[wi + 1U] = words[wi + 1U].empty() ? term1 : ("(" + words[wi + 1U] + " | " + term1 + ")");
                        }
                    } else if (sm->width <= 2048) {
                        std::vector<std::string> mwords; uint32_t mw = 0;
                        if (!lower_wide_expr(pm->value.get(), ctx, mwords, mw) || mwords.empty()) { ok = false; break; }
                        size_t mnw = (sm->width + 63U) / 64U;
                        for (size_t k = 0; k < mnw; ++k) {
                            uint32_t cw = (k + 1 == mnw && (sm->width & 63U) != 0) ? (sm->width & 63U) : 64U;
                            std::string mw_k = "((" + (k < mwords.size() ? mwords[k] : std::string("0ULL")) + ") & " + mask_str(cw) + ")";
                            uint32_t bpos = sm->offset + static_cast<uint32_t>(k * 64U);
                            uint32_t wi = bpos >> 6U;
                            uint32_t bo = bpos & 63U;
                            std::string term0 = (bo == 0) ? mw_k : ("(" + mw_k + " << " + std::to_string(bo) + "U)");
                            words[wi] = words[wi].empty() ? term0 : ("(" + words[wi] + " | " + term0 + ")");
                            if (bo + cw > 64U && wi + 1U < nw) {
                                std::string term1 = "(" + mw_k + " >> " + std::to_string(64U - bo) + "U)";
                                words[wi + 1U] = words[wi + 1U].empty() ? term1 : ("(" + words[wi + 1U] + " | " + term1 + ")");
                            }
                        }
                    } else {
                        ok = false; break;
                    }
                }
                if (ok) {
                    for (size_t wi = 0; wi < nw; ++wi) {
                        uint64_t def_m = 0ULL;
                        if (has_def && def_bits != 0ULL) {
                            uint32_t base_b = static_cast<uint32_t>(wi * 64U);
                            for (uint32_t b = 0; b < 64U && base_b + b < tot_w; ++b) {
                                if (covered[base_b + b] == 1) {
                                    // default only applies to bits not overridden; since covered is 1 for both,
                                    // we can only use def_bits if no non-default member overwrote it, or clear below.
                                }
                            }
                            // Only apply def_bits if def_bits == 0 (already 0); for def_bits == ~0ULL,
                            // simpler: require def_bits == 0ULL unless all members are covered.
                            (void)def_m;
                        }
                        if (words[wi].empty()) words[wi] = "0ULL";
                    }
                    if (!has_def || def_bits == 0ULL) {
                        out_words = std::move(words);
                        out_w = tot_w;
                        return true;
                    }
                }
            }
        }
        return false;
    }
    std::string cpp;
    uint32_t w = 0;
    bool s = false;
    if (lower_expr(node, ctx, cpp, w, s, 0) && w > 0 && w <= 64 && cpp.rfind("cas_ast_leaf_u64(", 0) != 0) {
        out_words.push_back("((" + cpp + ") & " + mask_str(w) + ")");
        out_w = w;
        return true;
    }
    return false;
}

bool AstNativeCodeGen::lower_wide_expr_4s(
    ExpressionNode* node,
    LowerCtx& ctx,
    std::vector<std::string>& out_a,
    std::vector<std::string>& out_b,
    uint32_t& out_w,
    uint32_t hint_w
) {
    out_a.clear();
    out_b.clear();
    out_w = 0;
    if (!node) return false;

    auto pack_bits_4s = [](std::vector<std::string>& dst_a, std::vector<std::string>& dst_b, uint32_t& dst_bit,
                           const std::vector<std::string>& src_a, const std::vector<std::string>& src_b, uint32_t sw) {
        uint32_t src_bit = 0;
        uint32_t rem = sw;
        while (rem > 0) {
            uint32_t dw = dst_bit >> 6U;
            uint32_t doff = dst_bit & 63U;
            uint32_t s_word = src_bit >> 6U;
            uint32_t soff = src_bit & 63U;
            uint32_t chunk = std::min({rem, 64U - doff, 64U - soff});
            std::string sa = (s_word < src_a.size()) ? src_a[s_word] : "0ULL";
            std::string sb = (s_word < src_b.size()) ? src_b[s_word] : "0ULL";
            auto emit_piece = [&](const std::string& wexpr) {
                std::string p = "(((" + wexpr + ") >> " + std::to_string(soff) + "U) & " + mask_str(chunk) + ")";
                if (doff > 0) p = "(" + p + " << " + std::to_string(doff) + "U)";
                return p;
            };
            std::string pa = emit_piece(sa);
            std::string pb = emit_piece(sb);
            dst_a[dw] = (dst_a[dw] == "0ULL") ? pa : ("(" + dst_a[dw] + " | " + pa + ")");
            dst_b[dw] = (dst_b[dw] == "0ULL") ? pb : ("(" + dst_b[dw] + " | " + pb + ")");
            rem -= chunk;
            src_bit += chunk;
            dst_bit += chunk;
        }
    };

    if (auto num = dynamic_cast<NumberNode*>(node)) {
        if (num->is_real) return false;
        if (num->is_unbased) {
            uint32_t w = hint_w;
            if (w == 0 || w > 2048) return false;
            size_t nw = (w + 63U) / 64U;
            char c = num->unbased_char;
            bool is_one = (c == '1');
            bool is_x = (c == 'x' || c == 'X');
            bool is_z = (c == 'z' || c == 'Z');
            for (size_t k = 0; k < nw; ++k) {
                uint32_t cw = (k + 1 == nw && (w & 63U) != 0) ? (w & 63U) : 64U;
                std::string m = mask_str(cw);
                out_a.push_back((is_one || is_x) ? m : "0ULL");
                out_b.push_back((is_x || is_z) ? m : "0ULL");
            }
            out_w = w;
            return true;
        }
        if (!num->wide_aval.empty()) {
            uint32_t w = (num->width > 0) ? num->width : static_cast<uint32_t>(num->wide_aval.size() * 64U);
            if (w == 0 || w > 2048) return false;
            size_t nw = (w + 63U) / 64U;
            for (size_t k = 0; k < nw; ++k) {
                uint32_t cw = (k + 1 == nw && (w & 63U) != 0) ? (w & 63U) : 64U;
                uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                uint64_t av = (k < num->wide_aval.size()) ? (num->wide_aval[k] & m) : 0ULL;
                uint64_t bv = (k < num->wide_bval.size()) ? (num->wide_bval[k] & m) : 0ULL;
                out_a.push_back(u64_lit(av));
                out_b.push_back(u64_lit(bv));
            }
            out_w = w;
            return true;
        }
        if (num->width == 0 || num->width > 64) return false;
        out_a.push_back(u64_lit(num->aval));
        out_b.push_back(u64_lit(num->bval));
        out_w = num->width;
        return true;
    }

    if (auto un = dynamic_cast<UnaryOpNode*>(node)) {
        if (un->op == "~") {
            std::vector<std::string> sa, sb;
            uint32_t sw = 0;
            if (lower_wide_expr_4s(un->operand.get(), ctx, sa, sb, sw, hint_w) && sw > 0 && sw <= 2048) {
                for (size_t k = 0; k < sa.size(); ++k) {
                    uint32_t cw = (k + 1 == sa.size() && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                    std::string m = mask_str(cw);
                    out_a.push_back("((~(" + sa[k] + ") | (" + sb[k] + ")) & " + m + ")");
                    out_b.push_back("((" + sb[k] + ") & " + m + ")");
                }
                out_w = sw;
                return true;
            }
        } else if (un->op == "!") {
            std::vector<std::string> sa, sb;
            uint32_t sw = 0;
            if (lower_wide_expr_4s(un->operand.get(), ctx, sa, sb, sw, 0) && sw > 0 && !sa.empty()) {
                std::string ca = sa[0], cb = sb[0];
                for (size_t k = 1; k < sa.size(); ++k) {
                    ca = "(" + ca + " | " + sa[k] + ")";
                    cb = "(" + cb + " | " + sb[k] + ")";
                }
                out_a.push_back("cas_lnot4s_a(" + ca + ", " + cb + ")");
                out_b.push_back("cas_lnot4s_b(" + ca + ", " + cb + ")");
                out_w = 1;
                return true;
            }
        }
    }

    if (auto bin = dynamic_cast<BinaryOpNode*>(node)) {
        if (bin->op == "&" || bin->op == "|" || bin->op == "^") {
            std::vector<std::string> la, lb, ra, rb;
            uint32_t lw = 0, rw = 0;
            bool ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, hint_w);
            bool ok_r = lower_wide_expr_4s(bin->rhs.get(), ctx, ra, rb, rw, ok_l ? lw : hint_w);
            if (!ok_l && ok_r) {
                ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, rw);
            }
            if (ok_l && ok_r && lw > 0 && rw > 0) {
                uint32_t tot = std::max(lw, rw);
                if (tot <= 2048) {
                    size_t nw = (tot + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        std::string lat = (k < la.size()) ? la[k] : "0ULL";
                        std::string lbt = (k < lb.size()) ? lb[k] : "0ULL";
                        std::string rat = (k < ra.size()) ? ra[k] : "0ULL";
                        std::string rbt = (k < rb.size()) ? rb[k] : "0ULL";
                        uint32_t cw = (k + 1 == nw && (tot & 63U) != 0) ? (tot & 63U) : 64U;
                        std::string m = mask_str(cw);
                        if (bin->op == "&") {
                            out_a.push_back("((((" + lat + ") & ~(" + lbt + ") & (" + rat + ") & ~(" + rbt + ")) | (((" + lbt + ") | (" + rbt + ")) & ~((~(" + lat + ") & ~(" + lbt + ")) | (~(" + rat + ") & ~(" + rbt + "))))) & " + m + ")");
                            out_b.push_back("((((" + lbt + ") | (" + rbt + ")) & ~((~(" + lat + ") & ~(" + lbt + ")) | (~(" + rat + ") & ~(" + rbt + ")))) & " + m + ")");
                        } else if (bin->op == "|") {
                            out_a.push_back("((((" + lat + ") & ~(" + lbt + ")) | ((" + rat + ") & ~(" + rbt + ")) | ((" + lbt + ") | (" + rbt + "))) & " + m + ")");
                            out_b.push_back("((((" + lbt + ") | (" + rbt + ")) & ~(((" + lat + ") & ~(" + lbt + ")) | ((" + rat + ") & ~(" + rbt + ")))) & " + m + ")");
                        } else {
                            out_a.push_back("((((" + lat + ") ^ (" + rat + ")) | (" + lbt + ") | (" + rbt + ")) & " + m + ")");
                            out_b.push_back("(((" + lbt + ") | (" + rbt + ")) & " + m + ")");
                        }
                    }
                    out_w = tot;
                    return true;
                }
            }
        } else if (bin->op == "&&" || bin->op == "||") {
            std::vector<std::string> la, lb, ra, rb;
            uint32_t lw = 0, rw = 0;
            if (lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, 0) &&
                lower_wide_expr_4s(bin->rhs.get(), ctx, ra, rb, rw, 0) &&
                lw > 0 && rw > 0 && !la.empty() && !ra.empty()) {
                std::string lca = la[0], lcb = lb[0], rca = ra[0], rcb = rb[0];
                for (size_t k = 1; k < la.size(); ++k) { lca = "(" + lca + " | " + la[k] + ")"; lcb = "(" + lcb + " | " + lb[k] + ")"; }
                for (size_t k = 1; k < ra.size(); ++k) { rca = "(" + rca + " | " + ra[k] + ")"; rcb = "(" + rcb + " | " + rb[k] + ")"; }
                const char* fn = (bin->op == "&&") ? "cas_land4s_" : "cas_lor4s_";
                out_a.push_back(std::string(fn) + "a(" + lca + ", " + lcb + ", " + rca + ", " + rcb + ")");
                out_b.push_back(std::string(fn) + "b(" + lca + ", " + lcb + ", " + rca + ", " + rcb + ")");
                out_w = 1;
                return true;
            }
        } else if (bin->op == "==" || bin->op == "!=" || bin->op == "===" || bin->op == "!==") {
            std::vector<std::string> la, lb, ra, rb;
            uint32_t lw = 0, rw = 0;
            bool ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, 0);
            bool ok_r = lower_wide_expr_4s(bin->rhs.get(), ctx, ra, rb, rw, ok_l ? lw : 0);
            if (!ok_l && ok_r) ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, rw);
            if (ok_l && ok_r && lw > 0 && rw > 0 && !la.empty() && !ra.empty()) {
                if (la.size() == 1 && ra.size() == 1) {
                    if (bin->op == "===") {
                        out_a.push_back("(((" + la[0] + ") == (" + ra[0] + ") && (" + lb[0] + ") == (" + rb[0] + ")) ? 1ULL : 0ULL)");
                        out_b.push_back("0ULL");
                    } else if (bin->op == "!==") {
                        out_a.push_back("(((" + la[0] + ") != (" + ra[0] + ") || (" + lb[0] + ") != (" + rb[0] + ")) ? 1ULL : 0ULL)");
                        out_b.push_back("0ULL");
                    } else if (bin->op == "==") {
                        out_a.push_back("cas_eq4s_a(" + la[0] + ", " + lb[0] + ", " + ra[0] + ", " + rb[0] + ")");
                        out_b.push_back("cas_eq4s_b(" + la[0] + ", " + lb[0] + ", " + ra[0] + ", " + rb[0] + ")");
                    } else {
                        out_a.push_back("cas_neq4s_a(" + la[0] + ", " + lb[0] + ", " + ra[0] + ", " + rb[0] + ")");
                        out_b.push_back("cas_eq4s_b(" + la[0] + ", " + lb[0] + ", " + ra[0] + ", " + rb[0] + ")");
                    }
                } else {
                    size_t nw = std::max(la.size(), ra.size());
                    if (bin->op == "===" || bin->op == "!==") {
                        std::string cond;
                        for (size_t k = 0; k < nw; ++k) {
                            std::string lak = (k < la.size()) ? la[k] : "0ULL";
                            std::string lbk = (k < lb.size()) ? lb[k] : "0ULL";
                            std::string rak = (k < ra.size()) ? ra[k] : "0ULL";
                            std::string rbk = (k < rb.size()) ? rb[k] : "0ULL";
                            if (k > 0) cond += " && ";
                            cond += "((" + lak + ") == (" + rak + ") && (" + lbk + ") == (" + rbk + "))";
                        }
                        out_a.push_back((bin->op == "===") ? ("((" + cond + ") ? 1ULL : 0ULL)") : ("((" + cond + ") ? 0ULL : 1ULL)"));
                        out_b.push_back("0ULL");
                    } else {
                        std::string any_b, all_eq;
                        for (size_t k = 0; k < nw; ++k) {
                            std::string lak = (k < la.size()) ? la[k] : "0ULL";
                            std::string lbk = (k < lb.size()) ? lb[k] : "0ULL";
                            std::string rak = (k < ra.size()) ? ra[k] : "0ULL";
                            std::string rbk = (k < rb.size()) ? rb[k] : "0ULL";
                            if (k > 0) { any_b += " | "; all_eq += " && "; }
                            any_b += "((" + lbk + ") | (" + rbk + "))";
                            all_eq += "((" + lak + ") == (" + rak + "))";
                        }
                        std::string eq_expr = (bin->op == "==") ? ("(" + all_eq + ")") : ("!(" + all_eq + ")");
                        out_a.push_back("(((" + any_b + ") != 0ULL) ? 1ULL : ((" + eq_expr + ") ? 1ULL : 0ULL))");
                        out_b.push_back("(((" + any_b + ") != 0ULL) ? 1ULL : 0ULL)");
                    }
                }
                out_w = 1;
                return true;
            }
        } else if (bin->op == "<" || bin->op == "<=" || bin->op == ">" || bin->op == ">=" ||
                   bin->op == "+" || bin->op == "-" || bin->op == "<<" || bin->op == ">>") {
            std::vector<std::string> la, lb, ra, rb;
            uint32_t lw = 0, rw = 0;
            bool ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, hint_w);
            bool ok_r = lower_wide_expr_4s(bin->rhs.get(), ctx, ra, rb, rw, (bin->op == "<<" || bin->op == ">>") ? 0 : (ok_l ? lw : hint_w));
            if (!ok_l && ok_r) ok_l = lower_wide_expr_4s(bin->lhs.get(), ctx, la, lb, lw, rw);
            if (ok_l && ok_r && lw > 0 && rw > 0 && la.size() == 1 && ra.size() == 1) {
                bool is_cmp = (bin->op == "<" || bin->op == "<=" || bin->op == ">" || bin->op == ">=");
                uint32_t rw_out = is_cmp ? 1U : std::min(64U, (bin->op == "<<" || bin->op == ">>") ? lw : std::max(lw, rw));
                if (hint_w > 0 && hint_w <= 64 && !is_cmp) rw_out = hint_w;
                std::string m = mask_str(rw_out);
                out_a.push_back("((((" + lb[0] + ") | (" + rb[0] + ")) == 0ULL) ? (((" + la[0] + ") " + bin->op + " (" + ra[0] + ")) & " + m + ") : " + m + ")");
                out_b.push_back("((((" + lb[0] + ") | (" + rb[0] + ")) != 0ULL) ? " + m + " : 0ULL)");
                out_w = rw_out;
                return true;
            }
        }
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(node)) {
        int64_t cond_c = 0;
        if (eval_const_i64(tern->condition.get(), ctx.engine, ctx.scope, cond_c, &ctx)) {
            ExpressionNode* taken = (cond_c != 0) ? tern->true_expr.get() : tern->false_expr.get();
            return lower_wide_expr_4s(taken, ctx, out_a, out_b, out_w, hint_w);
        }
        std::vector<std::string> ca_v, cb_v, ta, tb, fa, fb;
        uint32_t cw_c = 0, tw = 0, fw = 0;
        if (lower_wide_expr_4s(tern->condition.get(), ctx, ca_v, cb_v, cw_c, 1) && cw_c > 0 && !ca_v.empty()) {
            bool ok_t = lower_wide_expr_4s(tern->true_expr.get(), ctx, ta, tb, tw, hint_w);
            bool ok_f = lower_wide_expr_4s(tern->false_expr.get(), ctx, fa, fb, fw, ok_t ? tw : hint_w);
            if (!ok_t && ok_f) {
                ok_t = lower_wide_expr_4s(tern->true_expr.get(), ctx, ta, tb, tw, fw);
            }
            if (ok_t && ok_f && tw > 0 && fw > 0) {
                uint32_t tot = std::max(tw, fw);
                if (tot <= 2048) {
                    std::string ca = ca_v[0], cb = cb_v[0];
                    for (size_t k = 1; k < ca_v.size(); ++k) {
                        ca = "(" + ca + " | " + ca_v[k] + ")";
                        cb = "(" + cb + " | " + cb_v[k] + ")";
                    }
                    size_t nw = (tot + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        std::string tak = (k < ta.size()) ? ta[k] : "0ULL";
                        std::string tbk = (k < tb.size()) ? tb[k] : "0ULL";
                        std::string fak = (k < fa.size()) ? fa[k] : "0ULL";
                        std::string fbk = (k < fb.size()) ? fb[k] : "0ULL";
                        uint32_t cw_k = (k + 1 == nw && (tot & 63U) != 0) ? (tot & 63U) : 64U;
                        std::string m = mask_str(cw_k);
                        out_a.push_back("(cas_mux4s_a(" + ca + ", " + cb + ", " + tak + ", " + tbk + ", " + fak + ", " + fbk + ") & " + m + ")");
                        out_b.push_back("(cas_mux4s_b(" + ca + ", " + cb + ", " + tak + ", " + tbk + ", " + fak + ", " + fbk + ") & " + m + ")");
                    }
                    out_w = tot;
                    return true;
                }
            }
        }
    }

    if (auto cat = dynamic_cast<ConcatNode*>(node)) {
        if (cat->elements.empty()) return false;
        struct Piece { std::vector<std::string> a, b; uint32_t w; };
        std::vector<Piece> pieces;
        uint32_t total_w = 0;
        for (size_t idx = cat->elements.size(); idx-- > 0;) {
            if (auto rep = dynamic_cast<ReplicateNode*>(cat->elements[idx].get())) {
                int64_t cnt = 0;
                if (eval_const_i64(rep->count_expr.get(), ctx.engine, ctx.scope, cnt, &ctx) && cnt == 0) {
                    continue;
                }
            }
            Piece p;
            if (!lower_wide_expr_4s(cat->elements[idx].get(), ctx, p.a, p.b, p.w, 0) || p.w == 0) {
                return false;
            }
            total_w += p.w;
            if (total_w > 2048) return false;
            pieces.push_back(std::move(p));
        }
        if (total_w == 0) return false;
        size_t nw = (total_w + 63U) / 64U;
        out_a.assign(nw, "0ULL");
        out_b.assign(nw, "0ULL");
        uint32_t dst_bit = 0;
        for (const auto& p : pieces) {
            pack_bits_4s(out_a, out_b, dst_bit, p.a, p.b, p.w);
        }
        out_w = total_w;
        return true;
    }

    if (auto rep = dynamic_cast<ReplicateNode*>(node)) {
        int64_t count = 0;
        if (eval_const_i64(rep->count_expr.get(), ctx.engine, ctx.scope, count, &ctx) && count > 0 && count <= 2048) {
            std::vector<std::string> pa, pb;
            uint32_t pw = 0;
            if (lower_wide_expr_4s(rep->target_expr.get(), ctx, pa, pb, pw, 0) && pw > 0) {
                uint64_t total_w64 = static_cast<uint64_t>(count) * static_cast<uint64_t>(pw);
                if (total_w64 > 0 && total_w64 <= 2048) {
                    uint32_t total_w = static_cast<uint32_t>(total_w64);
                    size_t nw = (total_w + 63U) / 64U;
                    out_a.assign(nw, "0ULL");
                    out_b.assign(nw, "0ULL");
                    uint32_t dst_bit = 0;
                    for (int64_t c = 0; c < count; ++c) {
                        pack_bits_4s(out_a, out_b, dst_bit, pa, pb, pw);
                    }
                    out_w = total_w;
                    return true;
                }
            }
        }
    }

    if (auto ma = dynamic_cast<MemberAccessNode*>(node)) {
        if (ma->var_name.empty() && ma->index_expr) {
            uint32_t rnid = 0, roff = 0, rw = 0; bool rs = false; std::string rtype;
            if (resolve_net_slice_expr(ma, ctx, rnid, roff, rw, rs, rtype) && rw > 0 && rw <= 2048) {
                const auto& rnet = ctx.engine.netlist[rnid];
                if (rnet.width <= 2048) ctx.read_nids.push_back(rnid);
                else ctx.has_unlowered_stmt = true;
                if (rnet.width <= 64) {
                    out_a.push_back("((cas_read_net_4s_a(" + std::to_string(rnid) + "U, " + std::to_string(rnet.width) + "U) >> " + std::to_string(roff) + "U) & " + mask_str(rw) + ")");
                    out_b.push_back("((cas_read_net_4s_b(" + std::to_string(rnid) + "U, " + std::to_string(rnet.width) + "U) >> " + std::to_string(roff) + "U) & " + mask_str(rw) + ")");
                } else {
                    const char* fn_a = (rnet.width > 2048) ? "cas_read_huge_slice_4s_a(" : "cas_read_wide_slice_4s_a(";
                    const char* fn_b = (rnet.width > 2048) ? "cas_read_huge_slice_4s_b(" : "cas_read_wide_slice_4s_b(";
                    size_t nw = (rw + 63U) / 64U;
                    for (size_t k = 0; k < nw; ++k) {
                        uint32_t cw = (k + 1 == nw && (rw & 63U) != 0) ? (rw & 63U) : 64U;
                        out_a.push_back(std::string(fn_a) + std::to_string(rnid) + "U, " + std::to_string(roff + k * 64U) + "U, " + std::to_string(cw) + "U)");
                        out_b.push_back(std::string(fn_b) + std::to_string(rnid) + "U, " + std::to_string(roff + k * 64U) + "U, " + std::to_string(cw) + "U)");
                    }
                }
                out_w = rw;
                return true;
            }
        }
        if (ma->var_name.empty() && ma->index_expr) {
            std::vector<std::string> ba, bb; uint32_t bw = 0;
            bool ok_idx = lower_wide_expr_4s(ma->index_expr.get(), ctx, ba, bb, bw, 0);
            if (ok_idx && bw > 0 && bw <= 2048) {
                const PackedStructType* st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member("", ma->member_name, bw, ctx.scope);
                if (!st) {
                    for (const auto& kv : ctx.engine.struct_types) {
                        if (kv.second.total_width == bw && kv.second.get_member(ma->member_name)) {
                            st = &kv.second;
                            break;
                        }
                    }
                }
                const StructMember* sm = st ? st->get_member(ma->member_name) : nullptr;
                if (sm && sm->width > 0 && sm->width <= 2048 && sm->offset + sm->width <= bw) {
                    uint32_t m_off = sm->offset;
                    uint32_t m_w = sm->width;
                    bool sel_ok = true;
                    if (ma->has_member_select) {
                        int64_t msb_v = 0, lsb_v = 0;
                        if (!ma->member_msb_expr || !eval_const_i64(ma->member_msb_expr.get(), ctx.engine, ctx.scope, msb_v, &ctx)) {
                            sel_ok = false;
                        } else if (!ma->is_part_select) {
                            if (msb_v < 0 || msb_v >= m_w) sel_ok = false;
                            else { m_off += static_cast<uint32_t>(msb_v); m_w = 1U; }
                        } else {
                            if (!ma->member_lsb_expr || !eval_const_i64(ma->member_lsb_expr.get(), ctx.engine, ctx.scope, lsb_v, &ctx)) sel_ok = false;
                            else if (ma->is_plus_colon) {
                                if (msb_v < 0 || lsb_v <= 0 || msb_v + lsb_v > m_w) sel_ok = false;
                                else { m_off += static_cast<uint32_t>(msb_v); m_w = static_cast<uint32_t>(lsb_v); }
                            } else if (ma->is_minus_colon) {
                                int64_t lo = msb_v - lsb_v + 1;
                                if (lsb_v <= 0 || lo < 0 || msb_v >= m_w) sel_ok = false;
                                else { m_off += static_cast<uint32_t>(lo); m_w = static_cast<uint32_t>(lsb_v); }
                            } else {
                                int64_t lo = std::min(msb_v, lsb_v), hi = std::max(msb_v, lsb_v);
                                if (lo < 0 || hi >= m_w) sel_ok = false;
                                else { m_off += static_cast<uint32_t>(lo); m_w = static_cast<uint32_t>(hi - lo + 1); }
                            }
                        }
                    }
                    if (sel_ok && m_w > 0 && m_w <= 2048) {
                        size_t nw = (m_w + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                            uint32_t bpos = m_off + static_cast<uint32_t>(k * 64U);
                            uint32_t widx = bpos >> 6U;
                            uint32_t boff = bpos & 63U;
                            auto slice_word = [&](const std::vector<std::string>& vec) -> std::string {
                                std::string lo = (widx < vec.size()) ? vec[widx] : "0ULL";
                                if (boff == 0 || boff + cw <= 64U) {
                                    return "(((" + lo + ") >> " + std::to_string(boff) + "U) & " + mask_str(cw) + ")";
                                }
                                std::string hi = (widx + 1 < vec.size()) ? vec[widx + 1] : "0ULL";
                                return "((((" + lo + ") >> " + std::to_string(boff) + "U) | ((" + hi + ") << " + std::to_string(64U - boff) + "U)) & " + mask_str(cw) + ")";
                            };
                            out_a.push_back(slice_word(ba));
                            out_b.push_back(slice_word(bb));
                        }
                        out_w = m_w;
                        return true;
                    }
                }
            }
        }
        if (!ma->index_expr && !ma->has_member_select) {
            size_t flat_nid = ctx.engine.get_net_id(ctx.scope, ma->var_name + "." + ma->member_name);
            if (flat_nid != (size_t)-1 && flat_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(flat_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    if (net.width <= 64) {
                        out_a.push_back("cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U)");
                        out_b.push_back("cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U)");
                    } else {
                        size_t nw = (net.width + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                            out_a.push_back("cas_read_wide_slice_4s_a(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U)");
                            out_b.push_back("cas_read_wide_slice_4s_b(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U)");
                        }
                    }
                    out_w = net.width;
                    return true;
                }
            }
        }
        std::string eff_var = ma->var_name;
        std::string eff_mem = ma->member_name;
        size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                             ? static_cast<size_t>(ma->cached_net_id)
                             : ctx.engine.get_net_id(ctx.scope, eff_var);
        if (raw_nid == (size_t)-1) {
            auto dot_p = eff_var.find('.');
            if (dot_p != std::string::npos) {
                std::string base_var = eff_var.substr(0, dot_p);
                std::string sub_mem = eff_var.substr(dot_p + 1);
                size_t base_nid = ctx.engine.get_net_id(ctx.scope, base_var);
                if (base_nid != (size_t)-1) {
                    raw_nid = base_nid;
                    eff_var = base_var;
                    eff_mem = sub_mem + "." + eff_mem;
                }
            }
        }
        if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
            size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
            const auto& net = ctx.engine.netlist[nid];
            if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                bool mem_ok = resolve_member_on_net(ctx.engine, ctx.scope, eff_var, net.type_name, net.width,
                                                    eff_mem, ma->index_expr.get(), ma->has_member_select,
                                                    ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                    ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                    m_off, m_w, m_s, &ctx, true);
                if (!mem_ok && ma->index_expr) {
                    int64_t elem_cidx = 0;
                    if (eval_const_i64(ma->index_expr.get(), ctx.engine, ctx.scope, elem_cidx, &ctx)) {
                        std::string fp = eff_mem;
                        if (auto dp = fp.find('.'); dp != std::string::npos) fp = fp.substr(0, dp);
                        std::string tname = net.type_name;
                        if (auto bpos = tname.find('['); bpos != std::string::npos) {
                            tname = tname.substr(0, bpos);
                            while (!tname.empty() && tname.back() == ' ') tname.pop_back();
                        }
                        std::string net_scope;
                        if (auto dp = net.name.rfind('.'); dp != std::string::npos) net_scope = net.name.substr(0, dp);
                        const PackedStructType* st = (!tname.empty() && tname != "logic" && tname != "bit" && tname != "reg")
                                                     ? find_struct(ctx.engine, ctx.scope, tname) : nullptr;
                        if (!st && (tname.empty() || tname == "logic" || tname == "bit" || tname == "reg")) {
                            std::string cur_s = net_scope;
                            while (!cur_s.empty()) {
                                auto it_s = ctx.engine.var_to_struct_type.find(cur_s + "." + eff_var);
                                if (it_s != ctx.engine.var_to_struct_type.end()) {
                                    tname = it_s->second;
                                    if (auto bpos = tname.find('['); bpos != std::string::npos) {
                                        tname = tname.substr(0, bpos);
                                        while (!tname.empty() && tname.back() == ' ') tname.pop_back();
                                    }
                                    st = find_struct(ctx.engine, net_scope, tname);
                                    if (!st) st = find_struct(ctx.engine, ctx.scope, tname);
                                    break;
                                }
                                auto dp2 = cur_s.rfind('.');
                                if (dp2 == std::string::npos) break;
                                cur_s = cur_s.substr(0, dp2);
                            }
                        }
                        const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, eff_var);
                        if (!st) {
                            uint32_t elem_w_hint = 0;
                            if (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].size() > 0 &&
                                net.width % vdm->dimensions[0].size() == 0) {
                                elem_w_hint = static_cast<uint32_t>(net.width / vdm->dimensions[0].size());
                            }
                            if (elem_w_hint > 0) {
                                if (!net_scope.empty()) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, elem_w_hint, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, elem_w_hint, ctx.scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member("", fp, elem_w_hint, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member("", fp, elem_w_hint, ctx.scope);
                            }
                            if (!st) {
                                if (!net_scope.empty()) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, 0, net_scope);
                                if (!st) st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(tname, fp, 0, ctx.scope);
                                if (st && (st->total_width == 0 || net.width < st->total_width || (net.width % st->total_width != 0))) st = nullptr;
                            }
                        }
                        int64_t arr_low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                        bool arr_is_asc = (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].left < vdm->dimensions[0].right);
                        uint32_t fm_off = 0, fm_w = 0; bool fm_s = false;
                        if (st && st->total_width > 0 && !arr_is_asc &&
                            resolve_nested_member(ctx.engine, ctx.scope, st, eff_mem, fm_off, fm_w, fm_s) && fm_w > 0) {
                            bool ms_ok = !ma->has_member_select;
                            if (ma->has_member_select && ma->member_msb_expr) {
                                uint32_t in_off = 0, in_w = 0;
                                if (resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                        ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                        nullptr, fm_w, ctx.engine, ctx.scope, in_off, in_w, &ctx) &&
                                    in_w > 0 && in_off + in_w <= fm_w) {
                                    fm_off += in_off; fm_w = in_w; ms_ok = true;
                                }
                            }
                            int64_t ei = elem_cidx - arr_low;
                            int64_t bo = ei * (int64_t)st->total_width + (int64_t)fm_off;
                            if (ms_ok && ei >= 0 && bo >= 0 && (uint64_t)bo + fm_w <= net.width) {
                                m_off = static_cast<uint32_t>(bo);
                                m_w = fm_w;
                                m_s = fm_s;
                                mem_ok = true;
                            }
                        }
                    }
                }
                if (mem_ok && m_w > 0 && m_w <= 2048) {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    if (net.width <= 64) {
                        out_a.push_back("((cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + ")");
                        out_b.push_back("((cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(m_off) + "U) & " + mask_str(m_w) + ")");
                    } else {
                        const char* fn_a = (net.width > 2048) ? "cas_read_huge_slice_4s_a(" : "cas_read_wide_slice_4s_a(";
                        const char* fn_b = (net.width > 2048) ? "cas_read_huge_slice_4s_b(" : "cas_read_wide_slice_4s_b(";
                        size_t nw = (m_w + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                            out_a.push_back(std::string(fn_a) + std::to_string(nid) + "U, " + std::to_string(m_off + k * 64U) + "U, " + std::to_string(cw) + "U)");
                            out_b.push_back(std::string(fn_b) + std::to_string(nid) + "U, " + std::to_string(m_off + k * 64U) + "U, " + std::to_string(cw) + "U)");
                        }
                    }
                    out_w = m_w;
                    return true;
                }
            }
        }
        int64_t cval = 0;
        if (eval_const_i64(ma, ctx.engine, ctx.scope, cval, &ctx)) {
            uint32_t w = (hint_w > 0 && hint_w <= 64) ? hint_w : 32U;
            uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
            out_a.push_back(u64_lit(static_cast<uint64_t>(cval) & m));
            out_b.push_back("0ULL");
            out_w = w;
            return true;
        }
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(node)) {
        if (idx->extra_indices.empty() && !idx->has_bit_select && !ctx.locals.count(idx->name) &&
            ctx.engine.get_net_id(ctx.scope, idx->name) == (size_t)-1) {
            LogicVal cv;
            if (BytecodeCompiler::lookup_const_val(ctx.engine, ctx.scope, idx->name, cv, true) &&
                !cv.is_real && !cv.is_string && !cv.is_unpacked && cv.width > 0) {
                ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->msb_expr ? idx->msb_expr.get() : idx->index_expr.get());
                ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                uint32_t slsb = 0, sw = 0;
                if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                        nullptr, cv.width, ctx.engine, ctx.scope, slsb, sw, &ctx) &&
                    sw > 0 && sw <= 2048) {
                    LogicVal sl = cv.extract_slice(slsb, sw);
                    if (sl.bval == 0 && sl.wide_bval.empty()) {
                        size_t nw = (sw + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                            uint64_t m = (cw >= 64U) ? ~0ULL : ((1ULL << cw) - 1ULL);
                            uint64_t wv = (sw <= 64) ? (sl.aval & m) : ((k < sl.wide_aval.size()) ? (sl.wide_aval[k] & m) : 0ULL);
                            out_a.push_back(u64_lit(wv));
                            out_b.push_back("0ULL");
                        }
                        out_w = sw;
                        return true;
                    }
                }
            }
        }
        if (idx->extra_indices.empty() && !ctx.locals.count(idx->name) && idx->name.find('.') != std::string::npos &&
            ctx.engine.get_net_id(ctx.scope, idx->name) == (size_t)-1) {
            auto dot_p = idx->name.find('.');
            std::string dotted_base_var = idx->name.substr(0, dot_p);
            std::string dotted_mem_path = idx->name.substr(dot_p + 1);
            size_t bn = ctx.engine.get_net_id(ctx.scope, dotted_base_var);
            if (bn != (size_t)-1 && bn < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(bn);
                const auto& net = ctx.engine.netlist[nid];
                uint32_t base_off = 0, base_w = 0; bool ms = false;
                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                    resolve_member_on_net(ctx.engine, ctx.scope, dotted_base_var, net.type_name, net.width,
                                          dotted_mem_path, nullptr, false, nullptr, nullptr, false, false, false,
                                          base_off, base_w, ms, &ctx) && base_w > 0) {
                    ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->msb_expr ? idx->msb_expr.get() : idx->index_expr.get());
                    uint32_t slsb = 0, sw = 0;
                    bool got_slice = false;
                    int64_t iv = 0;
                    if (!idx->is_part_select && msb_e && eval_const_i64(msb_e, ctx.engine, ctx.scope, iv, &ctx) && iv >= 0) {
                        const PackedStructType* st = find_struct(ctx.engine, ctx.scope, net.type_name);
                        if (st) {
                            const StructMember* sm = st->get_member(dotted_mem_path);
                            if (sm && sm->width > 0) {
                                uint32_t ew = sm->elem_width;
                                if (ew == 0 && !sm->type_name.empty()) {
                                    if (const PackedStructType* mst = find_struct(ctx.engine, ctx.scope, sm->type_name)) ew = mst->total_width;
                                }
                                if (ew == 0 && sm->msb != sm->lsb) {
                                    uint32_t cnt = static_cast<uint32_t>(std::abs(sm->msb - sm->lsb) + 1);
                                    if (cnt > 0 && sm->width % cnt == 0) ew = sm->width / cnt;
                                }
                                if (ew > 0 && sm->width >= ew) {
                                    int64_t rel = (sm->msb >= sm->lsb) ? (iv - sm->lsb) : (sm->lsb - iv);
                                    if (rel >= 0 && static_cast<uint64_t>((rel + 1) * ew) <= sm->width) {
                                        slsb = static_cast<uint32_t>(rel) * ew;
                                        sw = ew;
                                        got_slice = true;
                                    }
                                }
                            }
                        }
                    } else if (idx->is_part_select && msb_e && idx->lsb_expr) {
                        int64_t mv = 0, lv = 0;
                        if (eval_const_i64(msb_e, ctx.engine, ctx.scope, mv, &ctx) &&
                            eval_const_i64(idx->lsb_expr.get(), ctx.engine, ctx.scope, lv, &ctx)) {
                            const PackedStructType* st = find_struct(ctx.engine, ctx.scope, net.type_name);
                            const StructMember* sm = st ? st->get_member(dotted_mem_path) : nullptr;
                            uint32_t ew = 1U;
                            int64_t m_lo = 0;
                            bool m_desc = true;
                            if (sm && sm->width > 0) {
                                if (sm->elem_width > 0) ew = sm->elem_width;
                                else if (!sm->type_name.empty()) {
                                    if (const PackedStructType* mst = find_struct(ctx.engine, ctx.scope, sm->type_name)) ew = mst->total_width;
                                } else if (sm->msb != sm->lsb) {
                                    uint32_t cnt = static_cast<uint32_t>(std::abs(sm->msb - sm->lsb) + 1);
                                    if (cnt > 0 && sm->width % cnt == 0) ew = sm->width / cnt;
                                }
                                m_lo = std::min(sm->msb, sm->lsb);
                                m_desc = (sm->msb >= sm->lsb);
                            }
                            if (ew > 0 && m_desc) {
                                int64_t lo_i = 0, cnt_i = 0;
                                if (idx->is_plus_colon) { lo_i = mv - m_lo; cnt_i = lv; }
                                else if (idx->is_minus_colon) { lo_i = (mv - lv + 1) - m_lo; cnt_i = lv; }
                                else { lo_i = std::min(mv, lv) - m_lo; cnt_i = std::abs(mv - lv) + 1; }
                                if (lo_i >= 0 && cnt_i > 0 && static_cast<uint64_t>(lo_i + cnt_i) * ew <= base_w) {
                                    slsb = static_cast<uint32_t>(lo_i) * ew;
                                    sw = static_cast<uint32_t>(cnt_i) * ew;
                                    got_slice = true;
                                }
                            }
                        }
                    }
                    if (got_slice && idx->has_bit_select) {
                        int64_t bm = 0, bl = 0;
                        if (!idx->bit_msb_expr || !eval_const_i64(idx->bit_msb_expr.get(), ctx.engine, ctx.scope, bm, &ctx)) {
                            got_slice = false;
                        } else if (idx->bit_lsb_expr) {
                            if (!eval_const_i64(idx->bit_lsb_expr.get(), ctx.engine, ctx.scope, bl, &ctx) || bm < bl || bl < 0 || bm >= static_cast<int64_t>(sw)) {
                                got_slice = false;
                            } else {
                                slsb += static_cast<uint32_t>(bl);
                                sw = static_cast<uint32_t>(bm - bl + 1);
                            }
                        } else {
                            if (bm < 0 || bm >= static_cast<int64_t>(sw)) {
                                got_slice = false;
                            } else {
                                slsb += static_cast<uint32_t>(bm);
                                sw = 1U;
                            }
                        }
                    }
                    if (got_slice && sw > 0 && sw <= 2048 && (base_off + slsb + sw) <= net.width) {
                        slsb += base_off;
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        if (net.width <= 64) {
                            out_a.push_back("((cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + ")");
                            out_b.push_back("((cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + ")");
                        } else {
                            const char* fn_a = (net.width > 2048) ? "cas_read_huge_slice_4s_a(" : "cas_read_wide_slice_4s_a(";
                            const char* fn_b = (net.width > 2048) ? "cas_read_huge_slice_4s_b(" : "cas_read_wide_slice_4s_b(";
                            size_t nw = (sw + 63U) / 64U;
                            for (size_t k = 0; k < nw; ++k) {
                                uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                out_a.push_back(std::string(fn_a) + std::to_string(nid) + "U, " + std::to_string(slsb + k * 64U) + "U, " + std::to_string(cw) + "U)");
                                out_b.push_back(std::string(fn_b) + std::to_string(nid) + "U, " + std::to_string(slsb + k * 64U) + "U, " + std::to_string(cw) + "U)");
                            }
                        }
                        out_w = sw;
                        return true;
                    }
                }
            }
        }
        if (idx->extra_indices.empty() && !idx->has_bit_select && !ctx.locals.count(idx->name)) {
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                    if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                        const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                        ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : (idx->index_expr ? idx->index_expr.get() : idx->msb_expr.get());
                        ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                        uint32_t slsb = 0, sw = 0;
                        if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                            vdm, net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) &&
                        sw > 0 && sw <= 2048) {
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        if (net.width <= 64) {
                            out_a.push_back("((cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + ")");
                            out_b.push_back("((cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + ")");
                        } else {
                            const char* fn_a = (net.width > 2048) ? "cas_read_huge_slice_4s_a(" : "cas_read_wide_slice_4s_a(";
                            const char* fn_b = (net.width > 2048) ? "cas_read_huge_slice_4s_b(" : "cas_read_wide_slice_4s_b(";
                            size_t nw = (sw + 63U) / 64U;
                            for (size_t k = 0; k < nw; ++k) {
                                uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                out_a.push_back(std::string(fn_a) + std::to_string(nid) + "U, " + std::to_string(slsb + k * 64U) + "U, " + std::to_string(cw) + "U)");
                                out_b.push_back(std::string(fn_b) + std::to_string(nid) + "U, " + std::to_string(slsb + k * 64U) + "U, " + std::to_string(cw) + "U)");
                            }
                        }
                        out_w = sw;
                        return true;
                    }
                    if (!idx->is_part_select && idx->index_expr && (!vdm || vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right)) {
                        uint64_t elem_w = 1;
                        bool dim_ok = true;
                        if (vdm && vdm->dimensions.size() > 1) {
                            for (size_t d = 1; d < vdm->dimensions.size(); ++d) {
                                int64_t sz = vdm->dimensions[d].size();
                                if (sz <= 0) { dim_ok = false; break; }
                                elem_w *= static_cast<uint64_t>(sz);
                            }
                        } else if (vdm && vdm->dimensions.size() == 1) {
                            int64_t sz0 = vdm->dimensions[0].size();
                            if (sz0 > 0 && net.width >= static_cast<uint64_t>(sz0) && net.width % static_cast<uint64_t>(sz0) == 0) {
                                elem_w = net.width / static_cast<uint64_t>(sz0);
                            }
                        }
                        if (dim_ok && elem_w > 0 && elem_w <= 2048) {
                            std::vector<std::string> ia, ib; uint32_t iw = 0;
                            if (lower_wide_expr_4s(idx->index_expr.get(), ctx, ia, ib, iw, 32) && iw > 0 && iw <= 64) {
                                ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                                int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                                const char* fn_a = (net.width > 2048) ? "cas_read_huge_slice_4s_a(" : (net.width <= 64 ? nullptr : "cas_read_wide_slice_4s_a(");
                                const char* fn_b = (net.width > 2048) ? "cas_read_huge_slice_4s_b(" : (net.width <= 64 ? nullptr : "cas_read_wide_slice_4s_b(");
                                size_t nw = (elem_w + 63ULL) / 64ULL;
                                for (size_t k = 0; k < nw; ++k) {
                                    uint32_t cw = (k + 1 == nw && (elem_w & 63ULL) != 0) ? static_cast<uint32_t>(elem_w & 63ULL) : 64U;
                                    std::string rd_a = fn_a
                                        ? (std::string(fn_a) + std::to_string(nid) + "U, (uint32_t)(_b + " + std::to_string(k * 64ULL) + "ULL), " + std::to_string(cw) + "U)")
                                        : ("((cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> (uint32_t)(_b + " + std::to_string(k * 64ULL) + "ULL)) & " + mask_str(cw) + ")");
                                    std::string rd_b = fn_b
                                        ? (std::string(fn_b) + std::to_string(nid) + "U, (uint32_t)(_b + " + std::to_string(k * 64ULL) + "ULL), " + std::to_string(cw) + "U)")
                                        : ("((cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U) >> (uint32_t)(_b + " + std::to_string(k * 64ULL) + "ULL)) & " + mask_str(cw) + ")");
                                    out_a.push_back("([&]() -> uint64_t { uint64_t _ib = (" + ib[0] + "); if (_ib != 0ULL) return " + mask_str(cw) + "; int64_t _i = (int64_t)(" + ia[0] + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL); return (_i >= 0 && _b + " + std::to_string(elem_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? " + rd_a + " : " + mask_str(cw) + "; }())");
                                    out_b.push_back("([&]() -> uint64_t { uint64_t _ib = (" + ib[0] + "); if (_ib != 0ULL) return " + mask_str(cw) + "; int64_t _i = (int64_t)(" + ia[0] + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL); return (_i >= 0 && _b + " + std::to_string(elem_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? " + rd_b + " : " + mask_str(cw) + "; }())");
                                }
                                out_w = static_cast<uint32_t>(elem_w);
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (auto id = dynamic_cast<IdentifierNode*>(node)) {
        if (!ctx.locals.count(id->name)) {
            size_t raw_nid = (id->is_bound && id->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(id->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, id->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    if (net.width <= 64) {
                        out_a.push_back("cas_read_net_4s_a(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U)");
                        out_b.push_back("cas_read_net_4s_b(" + std::to_string(nid) + "U, " + std::to_string(net.width) + "U)");
                    } else {
                        size_t nw = (net.width + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                            out_a.push_back("cas_read_wide_slice_4s_a(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U)");
                            out_b.push_back("cas_read_wide_slice_4s_b(" + std::to_string(nid) + "U, " + std::to_string(k * 64U) + "U, " + std::to_string(cw) + "U)");
                        }
                    }
                    out_w = net.width;
                    return true;
                }
            }
        }
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(node)) {
        if (scast->kind == CastKind::SIGNED || scast->kind == CastKind::UNSIGNED) {
            return lower_wide_expr_4s(scast->expr.get(), ctx, out_a, out_b, out_w, hint_w);
        }
        uint32_t tw = 0; bool resolved_w = false;
        if (scast->kind == CastKind::SIZE) {
            if (scast->target_width > 0 && scast->target_width <= 2048) {
                tw = scast->target_width; resolved_w = true;
            } else if (scast->size_expr) {
                int64_t wv = 0;
                if (eval_const_i64(scast->size_expr.get(), ctx.engine, ctx.scope, wv, &ctx) && wv > 0 && wv <= 2048) {
                    tw = static_cast<uint32_t>(wv); resolved_w = true;
                }
            }
        } else if (scast->kind == CastKind::TYPE && !scast->target_type_name.empty()) {
            if (const PackedStructType* st = find_struct(ctx.engine, ctx.scope, scast->target_type_name)) {
                if (st->total_width > 0 && st->total_width <= 2048) { tw = st->total_width; resolved_w = true; }
            }
            if (!resolved_w) {
                auto it_s = ctx.engine.simple_types.find(scast->target_type_name);
                if (it_s != ctx.engine.simple_types.end() && it_s->second.width > 0) { tw = it_s->second.width; resolved_w = true; }
                auto it_e = ctx.engine.enum_types.find(scast->target_type_name);
                if (!resolved_w && it_e != ctx.engine.enum_types.end() && it_e->second.width > 0) { tw = it_e->second.width; resolved_w = true; }
            }
        }
        if (resolved_w && tw > 0 && tw <= 2048) {
            std::vector<std::string> sa, sb;
            uint32_t sw = 0;
            if (lower_wide_expr_4s(scast->expr.get(), ctx, sa, sb, sw, tw) && sw > 0) {
                size_t nw = (tw + 63U) / 64U;
                for (size_t k = 0; k < nw; ++k) {
                    uint32_t cw = (k + 1 == nw && (tw & 63U) != 0) ? (tw & 63U) : 64U;
                    std::string m = mask_str(cw);
                    out_a.push_back("(" + (k < sa.size() ? sa[k] : std::string("0ULL")) + " & " + m + ")");
                    out_b.push_back("(" + (k < sb.size() ? sb[k] : std::string("0ULL")) + " & " + m + ")");
                }
                out_w = tw;
                return true;
            }
        }
    }

    // Constant folding for parameters / CVA6Cfg.* / localparams
    {
        int64_t cval = 0;
        if (eval_const_i64(node, ctx.engine, ctx.scope, cval, &ctx)) {
            uint32_t w = (hint_w > 0 && hint_w <= 64) ? hint_w : 64U;
            uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);
            out_a.push_back(u64_lit(static_cast<uint64_t>(cval) & m));
            out_b.push_back("0ULL");
            out_w = w;
            return true;
        }
    }

    return false;
}

bool AstNativeCodeGen::lower_stmt(
    StatementNode* stmt,
    LowerCtx& ctx,
    std::ostream& out,
    int indent
) {
    if (!stmt) return true;
    std::string pad(indent * 2, ' ');
    auto emit_exec_stmt_fallback = [&](StatementNode* s, std::ostream& o, const std::string& p) -> bool {
        if (!s || ctx.for_fixpoint || ctx.in_func) return false;
        if (!ctx.const_locals.empty()) {
            if (!ctx.locals.empty()) return false;
            if (!ctx.bp || !ctx.bp->proc || ctx.bp->proc->type != ProcessType::SEQUENTIAL) return false;
            ctx.has_unlowered_stmt = true;
            uint32_t si = ctx.reg_stmt(s);
            o << p << "{\n";
            o << p << "  _cas_rt.push_local_frame(_eng);\n";
            for (const auto& kv : ctx.const_locals) {
                o << p << "  _cas_rt.set_local_u64(_eng, \"" << kv.first << "\", 32U, "
                  << static_cast<uint64_t>(kv.second) << "ULL, true, \"\");\n";
            }
            o << p << "  _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
            o << p << "  _cas_rt.pop_local_frame(_eng);\n";
            o << p << "}\n";
            return true;
        }
        if (!ctx.locals.empty()) {
            if (!ctx.bp || !ctx.bp->proc || ctx.bp->proc->type != ProcessType::COMBINATIONAL) return false;
            if (ctx.scope.find("csr_regfile") == std::string::npos &&
                ctx.scope.find("issue_read_operands") == std::string::npos &&
                ctx.scope.find("scoreboard") == std::string::npos) return false;
            for (const auto& kv : ctx.locals) {
                if (kv.second.width == 0 || kv.second.width > 64) return false;
            }
            ctx.has_unlowered_stmt = true;
            uint32_t si = ctx.reg_stmt(s);
            o << p << "{\n";
            o << p << "  _cas_rt.push_local_frame(_eng);\n";
            for (const auto& kv : ctx.locals) {
                o << p << "  _cas_rt.set_local_u64(_eng, \"" << kv.first << "\", " << kv.second.width
                  << "U, " << kv.second.cname << ", " << (kv.second.is_signed ? "true" : "false")
                  << ", \"" << kv.second.type_name << "\");\n";
            }
            o << p << "  _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
            o << p << "  bool _loc_xz = false;\n";
            for (const auto& kv : ctx.locals) {
                o << p << "  " << kv.second.cname << " = _cas_rt.get_local_u64(_eng, \"" << kv.first
                  << "\", " << kv.second.cname << ", &_loc_xz) & " << mask_str(kv.second.width) << ";\n";
            }
            o << p << "  _cas_rt.pop_local_frame(_eng);\n";
            o << p << "  if (_loc_xz) return false;\n";
            o << p << "}\n";
            return true;
        }
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(s);
        o << p << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    };

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        auto saved_locs = ctx.locals;
        size_t sr = ctx.read_nids.size(), sw = ctx.write_nids.size();
        bool smw = ctx.has_mem_writes, sus = ctx.has_unlowered_stmt;
        std::ostringstream blk_ss;
        bool ok = true;
        for (const auto& s : blk->statements) {
            if (!lower_stmt(s.get(), ctx, blk_ss, indent)) {
                if (!emit_exec_stmt_fallback(s.get(), blk_ss, pad)) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok) {
            out << pad << "{\n" << blk_ss.str() << pad << "}\n";
            ctx.locals = std::move(saved_locs);
            return true;
        }
        ctx.locals = std::move(saved_locs);
        ctx.read_nids.resize(sr);
        ctx.write_nids.resize(sw);
        ctx.has_mem_writes = smw;
        ctx.has_unlowered_stmt = sus;
        return emit_exec_stmt_fallback(stmt, out, pad);
    }

    if (auto vd = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        if (vd->is_queue || vd->is_dynamic_array || vd->is_associative_array ||
            vd->is_class_handle || vd->is_covergroup_handle || vd->is_chandle ||
            vd->is_semaphore || vd->is_mailbox || vd->is_virtual_interface ||
            vd->is_unpacked_array || vd->is_static ||
            vd->type_name == "real" || vd->type_name == "shortreal" || vd->type_name == "string") {
            return false;
        }
        uint32_t eff_w = vd->width;
        if (!vd->type_name.empty()) {
            if (const PackedStructType* st = ctx.engine.evaluator.get_expr_eval().find_struct_type(vd->type_name, ctx.scope)) {
                if (st->total_width > 0) eff_w = st->total_width;
            } else {
                bool found_t = false;
                std::string cur_s = ctx.scope;
                while (true) {
                    std::string cand = cur_s.empty() ? vd->type_name : (cur_s + "." + vd->type_name);
                    auto it_si = ctx.engine.simple_types.find(cand);
                    if (it_si != ctx.engine.simple_types.end() && it_si->second.width > 0) {
                        eff_w = it_si->second.width; found_t = true; break;
                    }
                    auto it_et = ctx.engine.enum_types.find(cand);
                    if (it_et != ctx.engine.enum_types.end() && it_et->second.width > 0) {
                        eff_w = it_et->second.width; found_t = true; break;
                    }
                    if (cur_s.empty()) break;
                    auto dot = cur_s.rfind('.');
                    cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                }
                if (!found_t) {
                    auto colon = vd->type_name.find("::");
                    if (colon != std::string::npos) {
                        std::string pkg = vd->type_name.substr(0, colon);
                        std::string typ = vd->type_name.substr(colon + 2);
                        auto pit = ctx.engine.package_defs.find(pkg);
                        if (pit != ctx.engine.package_defs.end()) {
                            if (pit->second->simple_typedefs.count(typ) && pit->second->simple_typedefs.at(typ).width > 0)
                                eff_w = pit->second->simple_typedefs.at(typ).width;
                        }
                    } else {
                        for (const auto& pkg_pair : ctx.engine.package_defs) {
                            if (pkg_pair.second->simple_typedefs.count(vd->type_name) && pkg_pair.second->simple_typedefs.at(vd->type_name).width > 0) {
                                eff_w = pkg_pair.second->simple_typedefs.at(vd->type_name).width;
                                break;
                            }
                        }
                        if (ctx.engine.enum_types.count(vd->type_name) && ctx.engine.enum_types.at(vd->type_name).width > 0)
                            eff_w = ctx.engine.enum_types.at(vd->type_name).width;
                    }
                }
            }
        }
        if (!vd->packed_dimensions.empty()) {
            uint64_t tot_w = 0;
            for (const auto& pd : vd->packed_dimensions) {
                if (!pd.left_expr || !pd.right_expr) return false;
                int64_t m = 0, l = 0;
                if (!eval_const_i64(pd.left_expr.get(), ctx.engine, ctx.scope, m, &ctx) ||
                    !eval_const_i64(pd.right_expr.get(), ctx.engine, ctx.scope, l, &ctx)) {
                    return false;
                }
                uint64_t dim_w = (m >= l) ? static_cast<uint64_t>(m - l + 1) : static_cast<uint64_t>(l - m + 1);
                if (dim_w == 0 || dim_w > 64) return false;
                tot_w = (tot_w == 0) ? dim_w : (tot_w * dim_w);
                if (tot_w > 64) return false;
            }
            if (tot_w > 0) {
                if (vd->type_name.empty() || vd->type_name == "logic" || vd->type_name == "bit" || vd->type_name == "reg") {
                    eff_w = static_cast<uint32_t>(tot_w);
                } else {
                    uint64_t prod = static_cast<uint64_t>(eff_w) * tot_w;
                    if (prod > 64) return false;
                    eff_w = static_cast<uint32_t>(prod);
                }
            }
        }
        if (eff_w == 0 && vd->packed_dimensions.empty()) {
            if (vd->type_name.empty() || vd->type_name == "logic" || vd->type_name == "bit" || vd->type_name == "reg") eff_w = 1;
            else if (vd->type_name == "int" || vd->type_name == "integer" || vd->type_name == "int unsigned" || vd->type_name == "int signed") eff_w = 32;
            else if (vd->type_name == "byte" || vd->type_name == "byte unsigned") eff_w = 8;
            else if (vd->type_name == "shortint" || vd->type_name == "shortint unsigned") eff_w = 16;
            else if (vd->type_name == "longint" || vd->type_name == "longint unsigned") eff_w = 64;
        }
        if (eff_w == 0 || eff_w > 64) return false;
        std::string cname = "_loc_" + std::to_string(ctx.next_loc_id++);
        if (vd->init_expr) {
            std::string icpp; uint32_t iw = 0; bool is = false;
            if (!lower_expr(vd->init_expr.get(), ctx, icpp, iw, is, eff_w)) return false;
            out << pad << "uint64_t " << cname << " = 0ULL;\n";
            out << pad << "{\n";
            out << pad << "  bool _has_xz = false;\n";
            out << pad << "  " << cname << " = (" << icpp << ") & " << mask_str(eff_w) << ";\n";
            out << pad << "  if (_has_xz) return false;\n";
            out << pad << "}\n";
            ctx.locals[vd->var_name] = {cname, eff_w, vd->is_signed, vd->type_name};
        } else {
            ctx.locals[vd->var_name] = {cname, eff_w, vd->is_signed, vd->type_name};
            out << pad << "uint64_t " << cname << " = 0ULL;\n";
        }
        return true;
    }

    if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
        if ((ba->op == "=" || ba->op == "+=" || ba->op == "-=" || ba->op == "&=" || ba->op == "|=" || ba->op == "^=") &&
            ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            !ba->bit_idx && !ba->bit_lsb && !ba->bit_idx2 && !ba->bit_lsb2 &&
            ba->extra_indices.empty() && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            const std::string& lhs = ba->lhs_targets[0];
            auto lit = ctx.locals.find(lhs);
            if (lit != ctx.locals.end()) {
                std::string rcpp; uint32_t rw = 0; bool rs = false;
                if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, lit->second.width)) return false;
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                if (ba->op == "=") {
                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(lit->second.width) << ";\n";
                } else {
                    std::string op_ch = ba->op.substr(0, 1);
                    out << pad << "  uint64_t _v = (" << lit->second.cname << " " << op_ch << " (" << rcpp << ")) & " << mask_str(lit->second.width) << ";\n";
                }
                out << pad << "  if (_has_xz) return false;\n";
                out << pad << "  " << lit->second.cname << " = _v;\n";
                out << pad << "}\n";
                return true;
            }
            bool is_compound = (ba->op == "|=" || ba->op == "&=" || ba->op == "^=" || ba->op == "+=" || ba->op == "-=");
            if (ba->op != "=" && !is_compound) return false;
            size_t raw_nid = (ba->is_bound && ba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(ba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (!net.has_procedural_assign && net.width > 0 && net.width <= 64 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                    if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, net.width)) return false;
                    if (is_compound) ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    if (is_compound) {
                        std::string op_ch = ba->op.substr(0, 1);
                        std::string arr = ctx.for_fixpoint ? "nets" : "_cas_rt.nets_u64";
                        out << pad << "  uint64_t _cur = _cas_rt.nets_bval_mask[" << nid << "U] ? (_has_xz = true, 0ULL) : (" << arr << "[" << nid << "U] & " << mask_str(net.width) << ");\n";
                        out << pad << "  uint64_t _v = (_cur " << op_ch << " (" << rcpp << ")) & " << mask_str(net.width) << ";\n";
                    } else {
                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(net.width) << ";\n";
                    }
                    if (ctx.for_fixpoint) {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  cas_fp_write_u64(nets, " << nid << "U, " << net.width << "U, _v);\n";
                    } else if (ctx.locals.empty()) {
                        std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                        if (!is_compound && lower_wide_expr_4s(ba->rhs.get(), ctx, ra, rb, rw4, net.width) && ra.size() == 1 && rb.size() == 1 && ra[0].size() < 4096) {
                            out << pad << "  if (_has_xz) cas_inline_write_4s(_eng, " << nid << "U, " << net.width << "U, (" << ra[0] << "), (" << rb[0] << "));\n";
                            out << pad << "  else cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                        } else if (ctx.const_locals.empty()) {
                            uint32_t si = ctx.reg_stmt(stmt);
                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                            out << pad << "  else cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            out << pad << "  cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                        }
                    } else {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                    }
                    out << pad << "}\n";
                    return true;
                }
                if (is_compound) return false;
                if (!net.has_procedural_assign && net.width > 64 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    if (auto num = dynamic_cast<NumberNode*>(ba->rhs.get())) {
                        if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                            std::string fw = (num->unbased_char == '1') ? "~0ULL" : "0ULL";
                            if (net.width <= 2048) {
                                ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                out << pad << "cas_inline_write_wide_fill(_eng, " << nid << "U, " << net.width << "U, " << fw << ");\n";
                            } else {
                                ctx.has_mem_writes = true;
                                out << pad << "_cas_rt.write_wide_fill(_eng, " << nid << "U, " << fw << ");\n";
                            }
                            return true;
                        }
                    }
                    if (auto sid = dynamic_cast<IdentifierNode*>(ba->rhs.get())) {
                        if (!ctx.locals.count(sid->name) && !ctx.const_locals.count(sid->name)) {
                            size_t s_raw = (sid->is_bound && sid->cached_net_id != UINT32_MAX)
                                               ? static_cast<size_t>(sid->cached_net_id)
                                               : ctx.engine.get_net_id(ctx.scope, sid->name);
                            if (s_raw != (size_t)-1 && s_raw < ctx.engine.netlist.size()) {
                                size_t snid = ctx.engine.get_canonical_net_id(s_raw);
                                const auto& snet = ctx.engine.netlist[snid];
                                if (snet.width == net.width && snet.type_name != "real" && snet.type_name != "shortreal" && snet.type_name != "string") {
                                    if (net.width <= 2048) {
                                        ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                        out << pad << "cas_inline_copy_wide_net(_eng, " << nid << "U, " << snid << "U, " << net.width << "U);\n";
                                    } else {
                                        ctx.has_mem_writes = true;
                                        out << pad << "_cas_rt.copy_wide_net(_eng, " << nid << "U, " << snid << "U);\n";
                                    }
                                    return true;
                                }
                            }
                        }
                    }
                    if (auto ma_rhs = dynamic_cast<MemberAccessNode*>(ba->rhs.get())) {
                        if (!ma_rhs->index_expr && !ma_rhs->has_member_select &&
                            !ctx.locals.count(ma_rhs->var_name) && !ctx.const_locals.count(ma_rhs->var_name)) {
                            size_t s_raw = (ma_rhs->is_bound && ma_rhs->cached_net_id != UINT32_MAX)
                                               ? static_cast<size_t>(ma_rhs->cached_net_id)
                                               : ctx.engine.get_net_id(ctx.scope, ma_rhs->var_name);
                            if (s_raw != (size_t)-1 && s_raw < ctx.engine.netlist.size()) {
                                size_t snid = ctx.engine.get_canonical_net_id(s_raw);
                                const auto& snet = ctx.engine.netlist[snid];
                                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                                if (snet.width > 0 && snet.type_name != "real" && snet.type_name != "shortreal" && snet.type_name != "string" &&
                                    resolve_member_on_net(ctx.engine, ctx.scope, ma_rhs->var_name, snet.type_name, snet.width,
                                                          ma_rhs->member_name, nullptr, false, nullptr, nullptr,
                                                          false, false, false, m_off, m_w, m_s, &ctx, true) &&
                                    m_w == net.width) {
                                    if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    else ctx.has_mem_writes = true;
                                    out << pad << "_cas_rt.copy_from_huge_slice(_eng, " << nid << "U, " << snid << "U, " << m_off << "U, " << m_w << "U);\n";
                                    return true;
                                }
                            }
                        }
                    }
                    {
                        std::vector<std::string> wvec;
                        uint32_t ww = 0;
                        if (lower_wide_expr(ba->rhs.get(), ctx, wvec, ww) && !wvec.empty()) {
                            size_t nw = (net.width + 63U) / 64U;
                            if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            else ctx.has_mem_writes = true;
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _w[" << nw << "];\n";
                            for (size_t k = 0; k < nw; ++k) {
                                uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                                out << pad << "  _w[" << k << "] = (" << (k < wvec.size() ? wvec[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                            }
                            const char* wfn = (net.width <= 2048) ? "cas_inline_write_wide_words" : "_cas_rt.write_wide_words";
                            if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                std::vector<std::string> wa, wb; uint32_t ww4 = 0;
                                if (lower_wide_expr_4s(ba->rhs.get(), ctx, wa, wb, ww4, net.width) && !wa.empty()) {
                                    out << pad << "  if (_has_xz) {\n";
                                    out << pad << "    uint64_t _wa[" << nw << "], _wb[" << nw << "];\n";
                                    for (size_t k = 0; k < nw; ++k) {
                                        uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                                        out << pad << "    _wa[" << k << "] = (" << (k < wa.size() ? wa[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                                        out << pad << "    _wb[" << k << "] = (" << (k < wb.size() ? wb[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                                    }
                                    out << pad << "    _cas_rt.write_huge_slice_4s(_eng, " << nid << "U, 0U, " << net.width << "U, _wa, _wb);\n";
                                    out << pad << "  } else " << wfn << "(_eng, " << nid << "U, 0U, " << net.width << "U, _w);\n";
                                } else {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else " << wfn << "(_eng, " << nid << "U, 0U, " << net.width << "U, _w);\n";
                                }
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  " << wfn << "(_eng, " << nid << "U, 0U, " << net.width << "U, _w);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    }
                }
            }
            if (raw_nid == (size_t)-1) {
                std::string scoped_mem;
                if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, lhs, scoped_mem)) {
                    if (!mptr->is_real && mptr->word_width > 0) {
                        if (auto num = dynamic_cast<NumberNode*>(ba->rhs.get())) {
                            if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                ctx.has_mem_writes = true;
                                std::string fw = (num->unbased_char == '1') ? "~0ULL" : "0ULL";
                                out << pad << "_cas_rt.fill_mem(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], " << fw << ");\n";
                                return true;
                            }
                        }
                        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(ba->rhs.get())) {
                            if (ucat->elements.size() == 1) {
                                if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                                    if (pm->member_name == "default") {
                                        int64_t cv = 0;
                                    if (eval_const_i64(pm->value.get(), ctx.engine, ctx.scope, cv, &ctx) && cv == 0) {
                                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                        ctx.has_mem_writes = true;
                                        out << pad << "_cas_rt.fill_mem(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], 0ULL);\n";
                                        return true;
                                    }
                                    std::string vcpp; uint32_t vw = 0; bool vs = false;
                                    if (!mptr->is_real && mptr->word_width == 1 &&
                                        lower_expr(pm->value.get(), ctx, vcpp, vw, vs, 1) && vw == 1) {
                                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                        ctx.has_mem_writes = true;
                                        out << pad << "{\n";
                                        out << pad << "  bool _has_xz = false;\n";
                                        out << pad << "  uint64_t _fv = (((" << vcpp << ") & 1ULL) ? 1ULL : 0ULL);\n";
                                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                            uint32_t si = ctx.reg_stmt(stmt);
                                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                            out << pad << "  else _cas_rt.fill_mem(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _fv);\n";
                                        } else {
                                            out << pad << "  if (_has_xz) return false;\n";
                                            out << pad << "  _cas_rt.fill_mem(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _fv);\n";
                                        }
                                        out << pad << "}\n";
                                        return true;
                                    }
                                    }
                                }
                            }
                        }
                        if (auto sid = dynamic_cast<IdentifierNode*>(ba->rhs.get())) {
                            if (!ctx.locals.count(sid->name) && !ctx.const_locals.count(sid->name)) {
                                std::string s_scoped_mem;
                                if (MemoryArray* smem = resolve_memory_ptr(ctx.engine, ctx.scope, sid->name, s_scoped_mem)) {
                                    if (!smem->is_real && smem->word_width == mptr->word_width && smem->words.size() == mptr->words.size()) {
                                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                        uint32_t smi = ctx.reg_mem(smem, s_scoped_mem);
                                        ctx.has_mem_writes = true;
                                        out << pad << "_cas_rt.copy_mem(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _cas_rt.mems[" << smi << "U]);\n";
                                        return true;
                                    }
                                }
                            }
                        }
                    }
                }
                auto dp = lhs.find('.');
                if (dp != std::string::npos) {
                    std::string vname = lhs.substr(0, dp);
                    std::string mpath = lhs.substr(dp + 1);
                    size_t vraw = ctx.engine.get_net_id(ctx.scope, vname);
                    if (vraw != (size_t)-1 && vraw < ctx.engine.netlist.size()) {
                        size_t nid = ctx.engine.get_canonical_net_id(vraw);
                        const auto& net = ctx.engine.netlist[nid];
                        if (!net.has_procedural_assign && net.width > 0 &&
                            net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                            uint32_t m_off = 0, m_w = 0; bool m_s = false;
                            if (resolve_member_on_net(ctx.engine, ctx.scope, vname, net.type_name, net.width,
                                                          mpath, nullptr, false, nullptr, nullptr,
                                                          false, false, false, m_off, m_w, m_s, &ctx) && m_w > 0 && m_w <= 64) {
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, m_w)) return false;
                                std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                                : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                                if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                                if (ctx.for_fixpoint && net.width <= 2048) {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    if (net.width <= 64) {
                                        out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                    } else {
                                        out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                    }
                                } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            } else if (resolve_member_on_net(ctx.engine, ctx.scope, vname, net.type_name, net.width,
                                                             mpath, nullptr, false, nullptr, nullptr,
                                                             false, false, false, m_off, m_w, m_s, &ctx) && m_w > 64) {
                                if (m_w > 2048) {
                                    if (auto sid = dynamic_cast<IdentifierNode*>(ba->rhs.get())) {
                                        if (!ctx.locals.count(sid->name) && !ctx.const_locals.count(sid->name)) {
                                            size_t s_raw = (sid->is_bound && sid->cached_net_id != UINT32_MAX)
                                                               ? static_cast<size_t>(sid->cached_net_id)
                                                               : ctx.engine.get_net_id(ctx.scope, sid->name);
                                            if (s_raw != (size_t)-1 && s_raw < ctx.engine.netlist.size()) {
                                                size_t snid = ctx.engine.get_canonical_net_id(s_raw);
                                                const auto& snet = ctx.engine.netlist[snid];
                                                if (snet.width == m_w && snet.type_name != "real" && snet.type_name != "shortreal" && snet.type_name != "string") {
                                                    ctx.has_mem_writes = true;
                                                    out << pad << "_cas_rt.copy_huge_slice(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, " << snid << "U);\n";
                                                    return true;
                                                }
                                            }
                                        }
                                    }
                                } else {
                                std::vector<std::string> rwords;
                                uint32_t rw = 0;
                                if (lower_wide_expr(ba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                    if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    else ctx.has_mem_writes = true;
                                    uint32_t nw = (m_w + 63U) / 64U;
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                    for (uint32_t k = 0; k < nw; ++k) {
                                        std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                        uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                                        out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                    }
                                    out << pad << "  };\n";
                                    const char* wfn = (net.width <= 2048) ? "cas_inline_write_wide_words" : "_cas_rt.write_wide_words";
                                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _w);\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _w);\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            ba->bit_idx && ba->bit_idx2 && !ba->bit_lsb && !ba->bit_lsb2 &&
            ba->extra_indices.empty() && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            const std::string& lhs = ba->lhs_targets[0];
            size_t raw_nid = (ba->is_bound && ba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(ba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, lhs);
                int64_t i0 = 0, i1 = 0;
                if (!net.has_procedural_assign && net.width > 0 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                    vdm && vdm->dimensions.size() >= 2) {
                    uint64_t elem_w2 = 1;
                    for (size_t d = 2; d < vdm->dimensions.size(); ++d) {
                        int64_t sz = vdm->dimensions[d].size();
                        if (sz <= 0) { elem_w2 = 0; break; }
                        elem_w2 *= static_cast<uint64_t>(sz);
                    }
                    int64_t sz0 = vdm->dimensions[0].size();
                    int64_t sz1 = vdm->dimensions[1].size();
                    if (elem_w2 > 0 && sz0 > 0 && sz1 > 0 &&
                        eval_const_i64(ba->bit_idx.get(), ctx.engine, ctx.scope, i0, &ctx) &&
                        eval_const_i64(ba->bit_idx2.get(), ctx.engine, ctx.scope, i1, &ctx)) {
                        int64_t idx0 = (vdm->dimensions[0].left >= vdm->dimensions[0].right) ? (i0 - vdm->dimensions[0].low()) : (vdm->dimensions[0].high() - i0);
                        int64_t idx1 = (vdm->dimensions[1].left >= vdm->dimensions[1].right) ? (i1 - vdm->dimensions[1].low()) : (vdm->dimensions[1].high() - i1);
                        if (elem_w2 <= 64 && idx0 >= 0 && idx0 < sz0 && idx1 >= 0 && idx1 < sz1) {
                        uint64_t slsb = static_cast<uint64_t>(idx0) * static_cast<uint64_t>(sz1) * elem_w2 + static_cast<uint64_t>(idx1) * elem_w2;
                        uint32_t sw = static_cast<uint32_t>(elem_w2);
                        if (slsb + sw <= net.width) {
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, sw)) return false;
                            if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            else ctx.has_mem_writes = true;
                            std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                            : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                            if (ctx.for_fixpoint && net.width <= 2048) {
                                out << pad << "  if (_has_xz) return false;\n";
                                if (net.width <= 64) {
                                    out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                                } else {
                                    out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                                }
                            } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    } else if (elem_w2 > 64 && elem_w2 <= 2048 && net.width <= 2048 && sz0 > 0 && sz1 > 0 && idx0 >= 0 && idx0 < sz0 && idx1 >= 0 && idx1 < sz1) {
                        uint64_t slsb = static_cast<uint64_t>(idx0) * static_cast<uint64_t>(sz1) * elem_w2 + static_cast<uint64_t>(idx1) * elem_w2;
                        uint32_t sw = static_cast<uint32_t>(elem_w2);
                        if (slsb + sw <= net.width) {
                            std::vector<std::string> rwords; uint32_t rw = 0;
                            if (lower_wide_expr(ba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                uint32_t nw = (sw + 63U) / 64U;
                                ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                for (uint32_t k = 0; k < nw; ++k) {
                                    std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                    uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                    out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                }
                                out << pad << "  };\n";
                                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else cas_inline_write_wide_words(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  cas_inline_write_wide_words(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                        }
                    } else if (elem_w2 > 0 && elem_w2 <= 64 && sz0 > 0 && sz1 > 0 && !ctx.for_fixpoint) {
                        uint32_t sw = static_cast<uint32_t>(elem_w2);
                        std::string c0, c1, rcpp; uint32_t w0 = 0, w1 = 0, rw = 0; bool s0 = false, s1 = false, rs = false;
                        if (lower_expr(ba->bit_idx.get(), ctx, c0, w0, s0, 32) && w0 > 0 &&
                            lower_expr(ba->bit_idx2.get(), ctx, c1, w1, s1, 32) && w1 > 0 &&
                            lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, sw)) {
                            bool desc0 = (vdm->dimensions[0].left >= vdm->dimensions[0].right);
                            bool desc1 = (vdm->dimensions[1].left >= vdm->dimensions[1].right);
                            std::string i0_expr = desc0
                                ? ("((int64_t)(" + c0 + ") - (" + std::to_string(vdm->dimensions[0].low()) + "LL))")
                                : ("((" + std::to_string(vdm->dimensions[0].high()) + "LL) - (int64_t)(" + c0 + "))");
                            std::string i1_expr = desc1
                                ? ("((int64_t)(" + c1 + ") - (" + std::to_string(vdm->dimensions[1].low()) + "LL))")
                                : ("((" + std::to_string(vdm->dimensions[1].high()) + "LL) - (int64_t)(" + c1 + "))");
                            uint64_t stride0 = static_cast<uint64_t>(sz1) * elem_w2;
                            if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            else ctx.has_mem_writes = true;
                            std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                            : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  int64_t _i0 = " << i0_expr << ", _i1 = " << i1_expr << ";\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                            out << pad << "  if (_has_xz) return false;\n";
                            out << pad << "  if (_i0 >= 0 && _i0 < " << sz0 << "LL && _i1 >= 0 && _i1 < " << sz1 << "LL) {\n";
                            out << pad << "    uint64_t _b = (uint64_t)_i0 * " << stride0 << "ULL + (uint64_t)_i1 * " << sw << "ULL;\n";
                            out << pad << "    if (_b + " << sw << "ULL <= " << net.width << "ULL) "
                                << wfn << "(_eng, " << nid << "U, (uint32_t)_b, " << sw << "U, _v);\n";
                            out << pad << "  }\n";
                            out << pad << "}\n";
                            return true;
                        }
                    }
                }
            }
        }
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            (ba->bit_idx || ba->bit_lsb) && !ba->bit_idx2 && !ba->bit_lsb2 &&
            ba->extra_indices.empty() && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            const std::string& lhs = ba->lhs_targets[0];
            auto lit = ctx.locals.find(lhs);
            if (lit != ctx.locals.end() && lit->second.width > 0 && lit->second.width <= 64) {
                uint32_t slsb = 0, sw = 0;
                if (resolve_const_slice(ba->bit_idx.get(), ba->bit_lsb.get(), ba->bit_lsb != nullptr,
                                        ba->is_plus_colon, ba->is_minus_colon, nullptr, lit->second.width,
                                        ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0 && sw <= 64 && slsb + sw <= 64) {
                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                    if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, sw)) return false;
                    uint64_t m = (sw >= 64) ? ~0ULL : (((1ULL << sw) - 1ULL) << slsb);
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                    out << pad << "  if (_has_xz) return false;\n";
                    out << pad << "  " << lit->second.cname << " = (" << lit->second.cname << " & ~" << u64_lit(m) << ") | (_v << " << slsb << "U);\n";
                    out << pad << "}\n";
                    return true;
                }
                if (!ba->bit_lsb && ba->bit_idx) {
                    std::string icpp; uint32_t iw = 0; bool is = false;
                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                    if (lower_expr(ba->bit_idx.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                        lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, 1)) {
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  int64_t _idx = (int64_t)(" << icpp << ");\n";
                        out << pad << "  uint64_t _v = (" << rcpp << ") & 1ULL;\n";
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  if (_idx >= 0 && _idx < " << lit->second.width << ") " << lit->second.cname
                            << " = (" << lit->second.cname << " & ~(1ULL << _idx)) | (_v << _idx);\n";
                        out << pad << "}\n";
                        return true;
                    }
                }
            }
            size_t raw_nid = (ba->is_bound && ba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(ba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (!net.has_procedural_assign && net.width > 0 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, lhs);
                    uint32_t slsb = 0, sw = 0;
                    bool slice_ok = resolve_const_slice(ba->bit_idx.get(), ba->bit_lsb.get(), ba->bit_lsb != nullptr,
                                                        ba->is_plus_colon, ba->is_minus_colon, vdm, net.width,
                                                        ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0;
                    if (slice_ok && sw <= 64) {
                        std::string rcpp; uint32_t rw = 0; bool rs = false;
                        if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, sw)) return false;
                        if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                        else ctx.has_mem_writes = true;
                        std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                        : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                        if (ctx.for_fixpoint && net.width <= 2048) {
                            out << pad << "  if (_has_xz) return false;\n";
                            if (net.width <= 64) {
                                out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            } else {
                                out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            }
                        } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                            uint32_t si = ctx.reg_stmt(stmt);
                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                            out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            out << pad << "  " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                        }
                        out << pad << "}\n";
                        return true;
                    }
                    if (slice_ok && sw > 64 && sw <= 2048 && !ctx.for_fixpoint &&
                        !dynamic_cast<UnpackedConcatNode*>(ba->rhs.get())) {
                        std::vector<std::string> rwords; uint32_t rw = 0;
                        if (lower_wide_expr(ba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                            uint32_t nw = (sw + 63U) / 64U;
                            if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            else ctx.has_mem_writes = true;
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _w[" << nw << "] = {\n";
                            for (uint32_t k = 0; k < nw; ++k) {
                                std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                            }
                            out << pad << "  };\n";
                            const char* wfn = (net.width <= 2048) ? "cas_inline_write_wide_words" : "_cas_rt.write_wide_words";
                            if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  " << wfn << "(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    }
                    if (!ba->bit_lsb && ba->bit_idx) {
                        uint64_t elem_w = 1;
                        bool dim_ok = true;
                        if (vdm && vdm->dimensions.size() > 1) {
                            for (size_t d = 1; d < vdm->dimensions.size(); ++d) {
                                int64_t sz = vdm->dimensions[d].size();
                                if (sz <= 0) { dim_ok = false; break; }
                                elem_w *= static_cast<uint64_t>(sz);
                            }
                        } else if (vdm && vdm->dimensions.size() == 1) {
                            int64_t sz0 = vdm->dimensions[0].size();
                            if (sz0 > 0 && net.width >= static_cast<uint64_t>(sz0) && net.width % static_cast<uint64_t>(sz0) == 0) {
                                elem_w = net.width / static_cast<uint64_t>(sz0);
                            }
                        }
                        if (dim_ok && elem_w > 0 && elem_w <= 64) {
                            uint32_t ew = static_cast<uint32_t>(elem_w);
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (lower_expr(ba->bit_idx.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                                lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, ew)) {
                                bool desc0 = (!vdm || vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right);
                                int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                                int64_t high = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].high() : 0;
                                if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                else ctx.has_mem_writes = true;
                                std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                                : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                if (desc0) {
                                    out << pad << "  int64_t _idx = (int64_t)(" << icpp << ") - (" << std::to_string(low) << "LL);\n";
                                } else {
                                    out << pad << "  int64_t _idx = (" << std::to_string(high) << "LL) - (int64_t)(" << icpp << ");\n";
                                }
                                out << pad << "  uint64_t _b = (uint64_t)(_idx * " << elem_w << "LL);\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(ew) << ";\n";
                                if (ctx.for_fixpoint && net.width <= 2048) {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    if (net.width <= 64) {
                                        out << pad << "  if (_idx >= 0 && _b + " << ew << "ULL <= " << net.width << "ULL) cas_fp_write_slice_u64(nets, " << nid << "U, (uint32_t)_b, " << ew << "U, _v);\n";
                                    } else {
                                        out << pad << "  if (_idx >= 0 && _b + " << ew << "ULL <= " << net.width << "ULL) cas_write_wide_slice_u64(_eng, " << nid << "U, (uint32_t)_b, " << ew << "U, _v);\n";
                                    }
                                } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else if (_idx >= 0 && _b + " << ew << "ULL <= " << net.width << "ULL) " << wfn << "(_eng, " << nid << "U, (uint32_t)_b, " << ew << "U, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  if (_idx >= 0 && _b + " << ew << "ULL <= " << net.width << "ULL) " << wfn << "(_eng, " << nid << "U, (uint32_t)_b, " << ew << "U, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                }
            } else {
                auto dp = lhs.find('.');
                if (dp != std::string::npos) {
                    std::string vname = lhs.substr(0, dp);
                    std::string mpath = lhs.substr(dp + 1);
                    size_t vraw = ctx.engine.get_net_id(ctx.scope, vname);
                    if (vraw != (size_t)-1 && vraw < ctx.engine.netlist.size()) {
                        size_t nid = ctx.engine.get_canonical_net_id(vraw);
                        const auto& net = ctx.engine.netlist[nid];
                        if (!net.has_procedural_assign && net.width > 0 &&
                            net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                            uint32_t m_off = 0, m_w = 0; bool m_s = false;
                            if (resolve_member_on_net(ctx.engine, ctx.scope, vname, net.type_name, net.width,
                                                      mpath, ba->bit_lsb ? nullptr : ba->bit_idx.get(), ba->bit_lsb != nullptr,
                                                      ba->bit_idx.get(), ba->bit_lsb.get(), ba->bit_lsb != nullptr,
                                                      ba->is_plus_colon, ba->is_minus_colon,
                                                      m_off, m_w, m_s, &ctx, true, true) && m_w > 0 && m_w <= 64) {
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, m_w)) return false;
                                std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                                : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                                if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                else ctx.has_mem_writes = true;
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                                if (ctx.for_fixpoint && net.width <= 2048) {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    if (net.width <= 64) {
                                        out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                    } else {
                                        out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                    }
                                } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                } else if (ba->bit_idx && !ba->bit_lsb) {
                    std::string scoped_mem;
                    if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, lhs, scoped_mem)) {
                        if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 64) {
                            std::string icpp; uint32_t iw = 0; bool is = false;
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (lower_expr(ba->bit_idx.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                                lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, mptr->word_width)) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                ctx.has_mem_writes = true;
                                std::string idx_i64 = (is && iw < 64)
                                    ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                    : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  int64_t _idx = " << idx_i64 << ";\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(mptr->word_width) << ";\n";
                                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else _cas_rt.write_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  _cas_rt.write_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                } else if (ba->bit_idx && ba->bit_lsb && !ba->is_plus_colon && !ba->is_minus_colon) {
                    std::string scoped_mem;
                    if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, lhs, scoped_mem)) {
                        int64_t hi_v = 0, lo_v = 0;
                        if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 64 &&
                            eval_const_i64(ba->bit_idx.get(), ctx.engine, ctx.scope, hi_v, &ctx) &&
                            eval_const_i64(ba->bit_lsb.get(), ctx.engine, ctx.scope, lo_v, &ctx)) {
                            int64_t a_lo = std::min(hi_v, lo_v), a_hi = std::max(hi_v, lo_v);
                            if (a_hi - a_lo < 64) {
                                bool is_zero = false;
                                if (auto num = dynamic_cast<NumberNode*>(ba->rhs.get())) {
                                    if (num->is_unbased && num->unbased_char == '0') is_zero = true;
                                } else if (auto ucat = dynamic_cast<UnpackedConcatNode*>(ba->rhs.get())) {
                                    if (ucat->elements.size() == 1) {
                                        if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                                            int64_t cv = 0;
                                            if (pm->member_name == "default" && eval_const_i64(pm->value.get(), ctx.engine, ctx.scope, cv, &ctx) && cv == 0) {
                                                is_zero = true;
                                            }
                                        }
                                    }
                                }
                                if (is_zero) {
                                    uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                    ctx.has_mem_writes = true;
                                    out << pad << "for (int64_t _mi = " << a_lo << "LL; _mi <= " << a_hi << "LL; ++_mi) "
                                        << "_cas_rt.write_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _mi, 0ULL);\n";
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.size() == 1 && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            if (auto ma = dynamic_cast<MemberAccessNode*>(ba->lhs_target_exprs[0].get())) {
                if (auto lit = ctx.locals.find(ma->var_name); lit != ctx.locals.end()) {
                    if (!lit->second.type_name.empty() && !ma->index_expr && !ma->has_member_select) {
                        if (const PackedStructType* st = find_struct(ctx.engine, ctx.scope, lit->second.type_name)) {
                            uint32_t m_off = 0, m_w = 0; bool m_s = false;
                            if (resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, m_off, m_w, m_s) &&
                                m_w > 0 && m_w <= 64 && m_off + m_w <= lit->second.width) {
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, m_w)) {
                                    uint64_t clr_mask = (m_w >= 64U) ? 0ULL : ~(((1ULL << m_w) - 1ULL) << m_off);
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  " << lit->second.cname << " = ((" << lit->second.cname << " & " << u64_lit(clr_mask) << ") | (_v << " << m_off << "U)) & " << mask_str(lit->second.width) << ";\n";
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        }
                    }
                    return false;
                }
                size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                                     ? static_cast<size_t>(ma->cached_net_id)
                                     : ctx.engine.get_net_id(ctx.scope, ma->var_name);
                if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                    size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                    const auto& net = ctx.engine.netlist[nid];
                    if (!net.has_procedural_assign && net.width > 0 &&
                        net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                        uint32_t m_off = 0, m_w = 0; bool m_s = false;
                        if (resolve_member_on_net(ctx.engine, ctx.scope, ma->var_name, net.type_name, net.width,
                                                      ma->member_name, ma->index_expr.get(), ma->has_member_select,
                                                      ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                      ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                                      m_off, m_w, m_s, &ctx) && m_w > 0 && m_w <= 64) {
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, m_w)) return false;
                            std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                            : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                            if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                            if (ctx.for_fixpoint && net.width <= 2048) {
                                out << pad << "  if (_has_xz) return false;\n";
                                if (net.width <= 64) {
                                    out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                } else {
                                    out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                }
                            } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        } else if (m_w > 64 && m_w <= 2048) {
                            std::vector<std::string> rwords;
                            uint32_t rw = 0;
                            if (lower_wide_expr(ba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                size_t nw = (m_w + 63U) / 64U;
                                if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                else ctx.has_mem_writes = true;
                                const char* wfn = (net.width <= 2048) ? "cas_inline_write_wide_words" : "_cas_rt.write_wide_words";
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _w[" << nw << "];\n";
                                for (size_t k = 0; k < nw; ++k) {
                                    uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                                    out << pad << "  _w[" << k << "] = (" << (k < rwords.size() ? rwords[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                                }
                                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _w);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  " << wfn << "(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _w);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                }
            }
        }
        if ((ba->op == "+=" || ba->op == "-=" || ba->op == "^=" || ba->op == "&=" || ba->op == "|=") &&
            ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            !ba->bit_idx && !ba->bit_lsb && ba->extra_indices.empty() && ba->intra_delay == 0 && !ba->has_intra_event) {
            auto lit = ctx.locals.find(ba->lhs_targets[0]);
            if (lit != ctx.locals.end()) {
                std::string rcpp; uint32_t rw = 0; bool rs = false;
                if (lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, lit->second.width)) {
                    std::string cop = ba->op.substr(0, 1);
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _d = (" << rcpp << ");\n";
                    out << pad << "  if (_has_xz) return false;\n";
                    out << pad << "  " << lit->second.cname << " = (" << lit->second.cname << " " << cop << " _d) & " << mask_str(lit->second.width) << ";\n";
                    out << pad << "}\n";
                    return true;
                }
            }
        }
        if (ctx.in_func) {
        if (auto ret = dynamic_cast<ReturnStatementNode*>(stmt)) {
            if (!ret->expr) {
                out << pad << "return _fn_ret;\n";
                return true;
            }
            std::string rcpp; uint32_t rw = 0; bool rs = false;
            if (lower_expr(ret->expr.get(), ctx, rcpp, rw, rs, ctx.func_ret_w)) {
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _rv = (" << rcpp << ") & " << mask_str(ctx.func_ret_w) << ";\n";
                out << pad << "  if (_has_xz) { _fn_xz = true; return 0ULL; }\n";
                out << pad << "  return _rv;\n";
                out << pad << "}\n";
                return true;
            }
            return false;
        }
    }

    if (!ctx.locals.empty() || !ctx.const_locals.empty() || ctx.for_fixpoint) {
        return false;
    }
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        std::string nba_lhs = !nba->target.empty() ? nba->target
                            : (nba->lhs_targets.size() == 1 ? nba->lhs_targets[0] : std::string());
        if (!nba_lhs.empty() && nba->lhs_target_exprs.empty() &&
            !nba->bit_idx && !nba->bit_lsb && !nba->bit_idx2 && !nba->bit_lsb2 &&
            nba->extra_indices.empty() && !nba->stream_lhs && nba->intra_delay == 0 && !nba->has_intra_event) {
            const std::string& lhs = nba_lhs;
            size_t raw_nid = (nba->is_bound && nba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(nba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    if (net.width <= 64) {
                        std::string rcpp; uint32_t rw = 0; bool rs = false;
                        if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, net.width)) {
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(net.width) << ";\n";
                            if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                                if (lower_wide_expr_4s(nba->rhs.get(), ctx, ra, rb, rw4, net.width) && ra.size() == 1 && rb.size() == 1) {
                                    out << pad << "  if (_has_xz) cas_inline_nba_4s(_eng, " << nid << "U, " << net.width << "U, (" << ra[0] << "), (" << rb[0] << "));\n";
                                    out << pad << "  else cas_inline_nba_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                                } else {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else cas_inline_nba_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                                }
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  cas_inline_nba_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    } else {
                        if (auto num = dynamic_cast<NumberNode*>(nba->rhs.get())) {
                            if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                                std::string fw = (num->unbased_char == '1') ? "~0ULL" : "0ULL";
                                out << pad << "cas_inline_nba_wide_fill(_eng, " << nid << "U, " << net.width << "U, " << fw << ");\n";
                                return true;
                            }
                        }
                        if (auto ucat = dynamic_cast<UnpackedConcatNode*>(nba->rhs.get())) {
                            if (ucat->elements.size() == 1) {
                                if (auto pm = dynamic_cast<PatternMemberNode*>(ucat->elements[0].get())) {
                                    int64_t cv = 0;
                                    if (pm->member_name == "default" && eval_const_i64(pm->value.get(), ctx.engine, ctx.scope, cv, &ctx) && cv == 0) {
                                        out << pad << "cas_inline_nba_wide_fill(_eng, " << nid << "U, " << net.width << "U, 0ULL);\n";
                                        return true;
                                    }
                                }
                            }
                        }
                        if (auto sid = dynamic_cast<IdentifierNode*>(nba->rhs.get())) {
                            if (!ctx.locals.count(sid->name) && !ctx.const_locals.count(sid->name)) {
                                size_t s_raw = (sid->is_bound && sid->cached_net_id != UINT32_MAX)
                                                   ? static_cast<size_t>(sid->cached_net_id)
                                                   : ctx.engine.get_net_id(ctx.scope, sid->name);
                                if (s_raw != (size_t)-1 && s_raw < ctx.engine.netlist.size()) {
                                    size_t snid = ctx.engine.get_canonical_net_id(s_raw);
                                    const auto& snet = ctx.engine.netlist[snid];
                                    if (snet.width == net.width && snet.type_name != "real" && snet.type_name != "shortreal" && snet.type_name != "string") {
                                        out << pad << "cas_inline_nba_copy_wide_net(_eng, " << nid << "U, " << snid << "U, " << net.width << "U);\n";
                                        return true;
                                    }
                                }
                            }
                        }
                        if (net.width <= 2048) {
                            std::vector<std::string> rwords; uint32_t rw = 0;
                            if (lower_wide_expr(nba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                uint32_t nw = (net.width + 63U) / 64U;
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                for (uint32_t k = 0; k < nw; ++k) {
                                    std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                    uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                                    out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                }
                                out << pad << "  };\n";
                                if (ctx.locals.empty() && !ctx.for_fixpoint) {
                                    std::vector<std::string> wa, wb; uint32_t ww4 = 0;
                                    if (lower_wide_expr_4s(nba->rhs.get(), ctx, wa, wb, ww4, net.width) && !wa.empty() && wa[0].size() < 4096) {
                                        out << pad << "  if (_has_xz) {\n";
                                        out << pad << "    uint64_t _wa[" << nw << "], _wb[" << nw << "];\n";
                                        for (uint32_t k = 0; k < nw; ++k) {
                                            uint32_t cw = (k + 1 == nw && (net.width & 63U) != 0) ? (net.width & 63U) : 64U;
                                            out << pad << "    _wa[" << k << "] = (" << (k < wa.size() ? wa[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                                            out << pad << "    _wb[" << k << "] = (" << (k < wb.size() ? wb[k] : std::string("0ULL")) << ") & " << mask_str(cw) << ";\n";
                                        }
                                        out << pad << "    _cas_rt.nba_wide_words_4s(_eng, " << nid << "U, 0U, " << net.width << "U, _wa, _wb);\n";
                                        out << pad << "  } else cas_inline_nba_wide_words(_eng, " << nid << "U, " << net.width << "U, _w);\n";
                                    } else if (ctx.const_locals.empty()) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else cas_inline_nba_wide_words(_eng, " << nid << "U, " << net.width << "U, _w);\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  cas_inline_nba_wide_words(_eng, " << nid << "U, " << net.width << "U, _w);\n";
                                    }
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  cas_inline_nba_wide_words(_eng, " << nid << "U, " << net.width << "U, _w);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                }
            }
            if (raw_nid == (size_t)-1) {
                auto dp = lhs.find('.');
                if (dp != std::string::npos) {
                    std::string vname = lhs.substr(0, dp);
                    std::string mpath = lhs.substr(dp + 1);
                    size_t vraw = ctx.engine.get_net_id(ctx.scope, vname);
                    if (vraw != (size_t)-1 && vraw < ctx.engine.netlist.size()) {
                        size_t nid = ctx.engine.get_canonical_net_id(vraw);
                        const auto& net = ctx.engine.netlist[nid];
                        uint32_t m_off = 0, m_w = 0; bool m_s = false;
                        if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                            resolve_member_on_net(ctx.engine, ctx.scope, vname, net.type_name, net.width,
                                                  mpath, nullptr, false, nullptr, nullptr,
                                                  false, false, false, m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 64) {
                            std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                            if (net.width > 2048 && lower_wide_expr_4s(nba->rhs.get(), ctx, ra, rb, rw4, m_w) && !ra.empty()) {
                                out << pad << "_cas_rt.nba_net_slice_4s(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, " << ra[0] << ", " << rb[0] << ");\n";
                                return true;
                            }
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, m_w)) {
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  cas_inline_nba_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                }
            }
        }
        if (!nba_lhs.empty() && nba->lhs_target_exprs.empty() &&
            nba->bit_idx && nba->bit_idx2 && !nba->bit_lsb && !nba->bit_lsb2 &&
            nba->extra_indices.empty() && !nba->stream_lhs && nba->intra_delay == 0 && !nba->has_intra_event) {
            const std::string& lhs = nba_lhs;
            size_t raw_nid = (nba->is_bound && nba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(nba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, lhs);
                int64_t i0 = 0, i1 = 0;
                if (!net.has_procedural_assign && net.width > 0 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                    vdm && vdm->dimensions.size() >= 2 &&
                    eval_const_i64(nba->bit_idx.get(), ctx.engine, ctx.scope, i0, &ctx) &&
                    eval_const_i64(nba->bit_idx2.get(), ctx.engine, ctx.scope, i1, &ctx)) {
                    uint64_t elem_w2 = 1;
                    for (size_t d = 2; d < vdm->dimensions.size(); ++d) {
                        int64_t sz = vdm->dimensions[d].size();
                        if (sz <= 0) { elem_w2 = 0; break; }
                        elem_w2 *= static_cast<uint64_t>(sz);
                    }
                    int64_t sz0 = vdm->dimensions[0].size();
                    int64_t sz1 = vdm->dimensions[1].size();
                    int64_t idx0 = (vdm->dimensions[0].left >= vdm->dimensions[0].right) ? (i0 - vdm->dimensions[0].low()) : (vdm->dimensions[0].high() - i0);
                    int64_t idx1 = (vdm->dimensions[1].left >= vdm->dimensions[1].right) ? (i1 - vdm->dimensions[1].low()) : (vdm->dimensions[1].high() - i1);
                    if (elem_w2 > 0 && sz0 > 0 && sz1 > 0 && idx0 >= 0 && idx0 < sz0 && idx1 >= 0 && idx1 < sz1) {
                        uint64_t slsb = static_cast<uint64_t>(idx0) * static_cast<uint64_t>(sz1) * elem_w2 + static_cast<uint64_t>(idx1) * elem_w2;
                        uint32_t sw = static_cast<uint32_t>(elem_w2);
                        if (slsb + sw <= net.width) {
                            if (sw <= 64) {
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, sw)) {
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                                        if (lower_wide_expr_4s(nba->rhs.get(), ctx, ra, rb, rw4, sw) && ra.size() == 1 && rb.size() == 1) {
                                            out << pad << "  if (_has_xz) cas_inline_nba_slice_4s(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, (" << ra[0] << "), (" << rb[0] << "));\n";
                                            out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                                        } else {
                                            uint32_t si = ctx.reg_stmt(stmt);
                                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                            out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                                        }
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                            } else if (sw <= 2048 && net.width <= 2048) {
                                std::vector<std::string> rwords; uint32_t rw = 0;
                                if (lower_wide_expr(nba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                    uint32_t nw = (sw + 63U) / 64U;
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                    for (uint32_t k = 0; k < nw; ++k) {
                                        std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                        uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                        out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                    }
                                    out << pad << "  };\n";
                                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else _cas_rt.nba_wide_words(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  _cas_rt.nba_wide_words(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _w);\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        }
                    }
                }
            } else {
                int64_t i0 = 0, i1 = 0;
                if (eval_const_i64(nba->bit_idx.get(), ctx.engine, ctx.scope, i0, &ctx) &&
                    eval_const_i64(nba->bit_idx2.get(), ctx.engine, ctx.scope, i1, &ctx)) {
                    std::string scoped_mem;
                    if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, lhs + "[" + std::to_string(i0) + "]", scoped_mem)) {
                        if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 64) {
                            std::string rcpp; uint32_t rw = 0; bool rs = false;
                            if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, mptr->word_width)) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                ctx.has_mem_writes = true;
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(mptr->word_width) << ";\n";
                                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                    uint32_t si = ctx.reg_stmt(stmt);
                                    out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                    out << pad << "  else _cas_rt.nba_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], " << i1 << "LL, _v);\n";
                                } else {
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  _cas_rt.nba_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], " << i1 << "LL, _v);\n";
                                }
                                out << pad << "}\n";
                                return true;
                            }
                        } else if (!mptr->is_real && mptr->word_width > 64 && mptr->word_width <= 2048) {
                            std::vector<std::string> rwords; uint32_t rw = 0;
                            if (lower_wide_expr(nba->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                ctx.has_mem_writes = true;
                                uint32_t nw = (mptr->word_width + 63U) / 64U;
                                out << pad << "{\n";
                                out << pad << "  bool _has_xz = false;\n";
                                out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                for (uint32_t k = 0; k < nw; ++k) {
                                    std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                    uint32_t cw = (k + 1 == nw && (mptr->word_width & 63U) != 0) ? (mptr->word_width & 63U) : 64U;
                                    out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                }
                                out << pad << "  };\n";
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  _cas_rt.nba_mem_words(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], " << i1 << "LL, " << mptr->word_width << "U, _w);\n";
                                out << pad << "}\n";
                                return true;
                            }
                        }
                    }
                }
            }
        }
        if (!nba_lhs.empty() && nba->lhs_target_exprs.empty() &&
            (nba->bit_idx || nba->bit_lsb) && !nba->bit_idx2 && !nba->bit_lsb2 &&
            nba->extra_indices.empty() && !nba->stream_lhs && nba->intra_delay == 0 && !nba->has_intra_event) {
            const std::string& lhs = nba_lhs;
            size_t raw_nid = (nba->is_bound && nba->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(nba->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, lhs);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, lhs);
                uint32_t slsb = 0, sw = 0;
                if (!net.has_procedural_assign && net.width > 0 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                    resolve_const_slice(nba->bit_idx.get(), nba->bit_lsb.get(), nba->bit_lsb != nullptr,
                                        nba->is_plus_colon, nba->is_minus_colon, vdm, net.width,
                                        ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0 && sw <= 64) {
                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                    if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, sw)) {
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                            std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                            if (lower_wide_expr_4s(nba->rhs.get(), ctx, ra, rb, rw4, sw) && ra.size() == 1 && rb.size() == 1) {
                                out << pad << "  if (_has_xz) cas_inline_nba_slice_4s(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, (" << ra[0] << "), (" << rb[0] << "));\n";
                                out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            } else {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            out << pad << "  cas_inline_nba_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                        }
                        out << pad << "}\n";
                        return true;
                    }
                }
            } else if (nba->bit_idx && !nba->bit_lsb && nba->rhs) {
                std::string scoped_mem;
                if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, lhs, scoped_mem)) {
                    if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 2048) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(nba->bit_idx.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                            std::string idx_i64 = (is && iw < 64)
                                ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                            if (nba->bit_idx2 && nba->bit_lsb2 && nba->is_plus_colon2) {
                                int64_t sw_i64 = 0;
                                if (eval_const_i64(nba->bit_lsb2.get(), ctx.engine, ctx.scope, sw_i64, &ctx) && sw_i64 > 0 && sw_i64 <= 64) {
                                    uint32_t sw = static_cast<uint32_t>(sw_i64);
                                    std::string lcpp; uint32_t lw = 0; bool ls = false;
                                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                                    if (lower_expr(nba->bit_idx2.get(), ctx, lcpp, lw, ls, 32) && lw > 0 &&
                                        lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, sw)) {
                                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                        ctx.has_mem_writes = true;
                                        out << pad << "{\n";
                                        out << pad << "  bool _has_xz = false;\n";
                                        out << pad << "  int64_t _idx = " << idx_i64 << ";\n";
                                        out << pad << "  uint32_t _lsb = (uint32_t)((" << lcpp << ") & " << mask_str(lw) << ");\n";
                                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                            uint32_t si = ctx.reg_stmt(stmt);
                                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                            out << pad << "  else _cas_rt.nba_mem_slice_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _lsb, " << sw << "U, _v);\n";
                                        } else {
                                            out << pad << "  if (_has_xz) return false;\n";
                                            out << pad << "  _cas_rt.nba_mem_slice_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _lsb, " << sw << "U, _v);\n";
                                        }
                                        out << pad << "}\n";
                                        return true;
                                    }
                                }
                            } else if (!nba->bit_idx2 && !nba->bit_lsb2 && mptr->word_width <= 64) {
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, mptr->word_width)) {
                                    uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                                    ctx.has_mem_writes = true;
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  int64_t _idx = " << idx_i64 << ";\n";
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(mptr->word_width) << ";\n";
                                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else _cas_rt.nba_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  _cas_rt.nba_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (nba->lhs_targets.size() == 1 && nba->lhs_target_exprs.size() == 1 && !nba->stream_lhs && nba->intra_delay == 0 && !nba->has_intra_event) {
            if (auto ma = dynamic_cast<MemberAccessNode*>(nba->lhs_target_exprs[0].get())) {
                std::string eff_var = ma->var_name;
                std::string eff_mem = ma->member_name;
                size_t raw_nid = (ma->is_bound && ma->cached_net_id != UINT32_MAX)
                                     ? static_cast<size_t>(ma->cached_net_id)
                                     : ctx.engine.get_net_id(ctx.scope, eff_var);
                if (raw_nid == (size_t)-1) {
                    auto dot_p = eff_var.find('.');
                    if (dot_p != std::string::npos) {
                        std::string base_var = eff_var.substr(0, dot_p);
                        std::string sub_mem = eff_var.substr(dot_p + 1);
                        size_t base_nid = ctx.engine.get_net_id(ctx.scope, base_var);
                        if (base_nid != (size_t)-1) {
                            raw_nid = base_nid;
                            eff_var = base_var;
                            eff_mem = sub_mem + "." + eff_mem;
                        }
                    }
                }
                if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                    size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                    const auto& net = ctx.engine.netlist[nid];
                    uint32_t m_off = 0, m_w = 0; bool m_s = false;
                    if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                        resolve_member_on_net(ctx.engine, ctx.scope, eff_var, net.type_name, net.width,
                                              eff_mem, ma->index_expr.get(), ma->has_member_select,
                                              ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                              ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                              m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 64) {
                        std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                        if (net.width > 2048 && lower_wide_expr_4s(nba->rhs.get(), ctx, ra, rb, rw4, m_w) && !ra.empty()) {
                            out << pad << "_cas_rt.nba_net_slice_4s(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, " << ra[0] << ", " << rb[0] << ");\n";
                            return true;
                        }
                        std::string rcpp; uint32_t rw = 0; bool rs = false;
                        if (lower_expr(nba->rhs.get(), ctx, rcpp, rw, rs, m_w)) {
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                            if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  cas_inline_nba_slice_u64(_eng, " << nid << "U, " << m_off << "U, " << m_w << "U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    }
                }
            }
        }
        if (!ctx.locals.empty() || !ctx.const_locals.empty() || ctx.for_fixpoint) return false;
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto ifs = dynamic_cast<IfStatementNode*>(stmt)) {
        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
            int64_t cond_cval = 0;
            if (eval_const_i64(ifs->condition.get(), ctx.engine, ctx.scope, cond_cval, &ctx)) {
                LogicVal ev = ctx.engine.evaluator.eval_expr(ifs->condition.get(), ctx.scope);
                if (ev.is_2state() && ((ev.to_bool() ? 1LL : 0LL) == (cond_cval != 0 ? 1LL : 0LL))) {
                    const auto& branch = (cond_cval != 0) ? ifs->then_branch : ifs->else_branch;
                    for (const auto& s : branch) {
                        if (!lower_stmt(s.get(), ctx, out, indent)) {
                            if (!emit_exec_stmt_fallback(s.get(), out, pad)) {
                                return false;
                            }
                        }
                    }
                    return true;
                }
            }
        }
        auto saved_locs = ctx.locals;
        size_t sr = ctx.read_nids.size(), sw = ctx.write_nids.size();
        bool smw = ctx.has_mem_writes, sus = ctx.has_unlowered_stmt;
        std::string ccpp; uint32_t cw = 0; bool cs = false;
        std::ostringstream then_ss, else_ss;
        bool ok_cond = lower_expr(ifs->condition.get(), ctx, ccpp, cw, cs, 1);
        bool then_ok = false, else_ok = false;
        size_t tr = sr, tw = sw;
        bool tmw = smw, tus = sus;
        if (ok_cond) {
            then_ok = true;
            for (const auto& s : ifs->then_branch) {
                if (!lower_stmt(s.get(), ctx, then_ss, indent + 1)) {
                    if (!emit_exec_stmt_fallback(s.get(), then_ss, pad + "  ")) {
                        then_ok = false;
                        break;
                    }
                }
            }
            if (!then_ok) {
                ctx.locals = saved_locs;
                ctx.read_nids.resize(sr);
                ctx.write_nids.resize(sw);
                ctx.has_mem_writes = smw;
                ctx.has_unlowered_stmt = sus;
                then_ss.str("");
                then_ss.clear();
            } else {
                tr = ctx.read_nids.size();
                tw = ctx.write_nids.size();
                tmw = ctx.has_mem_writes;
                tus = ctx.has_unlowered_stmt;
                ctx.locals = saved_locs;
            }
            else_ok = true;
            for (const auto& s : ifs->else_branch) {
                if (!lower_stmt(s.get(), ctx, else_ss, indent + 1)) {
                    if (!emit_exec_stmt_fallback(s.get(), else_ss, pad + "  ")) {
                        else_ok = false;
                        break;
                    }
                }
            }
            if (!else_ok) {
                ctx.locals = saved_locs;
                ctx.read_nids.resize(tr);
                ctx.write_nids.resize(tw);
                ctx.has_mem_writes = tmw;
                ctx.has_unlowered_stmt = tus;
                else_ss.str("");
                else_ss.clear();
            }
        }
        bool partial_fallback = ok_cond && (then_ok != else_ok) &&
            saved_locs.empty() && !ctx.for_fixpoint && !ctx.in_func &&
            (ctx.const_locals.empty() || (ctx.bp && ctx.bp->proc && ctx.bp->proc->type == ProcessType::SEQUENTIAL));
        if (partial_fallback) {
            ctx.locals = saved_locs;
            if (!then_ok) {
                if (!emit_exec_stmt_fallback(stmt, then_ss, pad + "    ")) partial_fallback = false;
            } else {
                if (!emit_exec_stmt_fallback(stmt, else_ss, pad + "    ")) partial_fallback = false;
            }
        }
        bool ok = ok_cond && ((then_ok && else_ok) || partial_fallback);
        if (!ok) {
            ctx.locals = std::move(saved_locs);
            ctx.read_nids.resize(sr);
            ctx.write_nids.resize(sw);
            ctx.has_mem_writes = smw;
            ctx.has_unlowered_stmt = sus;
            return emit_exec_stmt_fallback(stmt, out, pad);
        }
        out << pad << "{\n";
        out << pad << "  bool _has_xz = false;\n";
        out << pad << "  uint64_t _cond = (" << ccpp << ");\n";
        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
            uint32_t si = ctx.reg_stmt(stmt);
            out << pad << "  if (_has_xz) {\n";
            out << pad << "    _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
            out << pad << "  } else if (_cond != 0ULL) {\n";
        } else if (ctx.locals.empty() && !ctx.for_fixpoint) {
            std::vector<std::string> ca, cb; uint32_t cw4 = 0;
            if (lower_wide_expr_4s(ifs->condition.get(), ctx, ca, cb, cw4, 1) && ca.size() == 1 && cb.size() == 1 && ca[0].size() < 2048) {
                out << pad << "  if (_has_xz) { uint64_t _ca = (" << ca[0] << "), _cb = (" << cb[0] << "); _cond = ((_ca & ~_cb) != 0ULL) ? 1ULL : 0ULL; }\n";
                out << pad << "  if (_cond != 0ULL) {\n";
            } else {
                out << pad << "  if (_has_xz) return false;\n";
                out << pad << "  if (_cond != 0ULL) {\n";
            }
        } else {
            out << pad << "  if (_has_xz) return false;\n";
            out << pad << "  if (_cond != 0ULL) {\n";
        }
        out << then_ss.str();
        if (!ifs->else_branch.empty()) {
            out << pad << "  } else {\n";
            out << else_ss.str();
        }
        out << pad << "  }\n";
        out << pad << "}\n";
        ctx.locals = std::move(saved_locs);
        return true;
    }

    if (auto cs = dynamic_cast<CaseStatementNode*>(stmt)) {
        if (cs->case_type == CaseType::CASE || cs->case_type == CaseType::CASEZ ||
            cs->case_type == CaseType::CASEX || cs->case_type == CaseType::CASE_INSIDE) {
            auto saved_locs = ctx.locals;
            size_t sr = ctx.read_nids.size(), sw_sz = ctx.write_nids.size();
            bool smw = ctx.has_mem_writes, sus = ctx.has_unlowered_stmt;
            std::string scpp; uint32_t sw = 0; bool ss = false;
            if (lower_expr(cs->selector.get(), ctx, scpp, sw, ss, 0) && sw > 0 && sw <= 64) {
                std::ostringstream body_ss;
                bool ok = true;
                bool first = true;
                for (const auto& item : cs->items) {
                    if (item.is_default) continue;
                    std::vector<std::string> cond_arms;
                    auto add_match_expr = [&](ExpressionNode* me) -> bool {
                        if (cs->case_type == CaseType::CASE_INSIDE) {
                            if (auto num = dynamic_cast<NumberNode*>(me)) {
                                if (!num->is_real && !num->is_unbased && num->wide_aval.empty() && num->width > 0 && num->width <= 64 && num->bval != 0) {
                                    uint64_t smask = (sw >= 64) ? ~0ULL : ((1ULL << sw) - 1ULL);
                                    uint64_t care = (~num->bval) & smask;
                                    uint64_t mval = num->aval & care;
                                    cond_arms.push_back("((_sel & " + u64_lit(care) + ") == " + u64_lit(mval) + ")");
                                    return true;
                                }
                            }
                        } else if (cs->case_type != CaseType::CASE) {
                            if (auto num = dynamic_cast<NumberNode*>(me)) {
                                if (!num->is_real && !num->is_unbased && num->wide_aval.empty() && num->width > 0 && num->width <= 64) {
                                    uint64_t dont_care = (cs->case_type == CaseType::CASEX) ? num->bval : (num->bval & num->aval);
                                    if (cs->case_type == CaseType::CASEZ && (num->bval & ~num->aval) != 0ULL) return false;
                                    uint64_t smask = (sw >= 64) ? ~0ULL : ((1ULL << sw) - 1ULL);
                                    uint64_t cmask = (~dont_care) & smask;
                                    uint64_t mval = num->aval & cmask;
                                    cond_arms.push_back("((_sel & " + u64_lit(cmask) + ") == " + u64_lit(mval) + ")");
                                    return true;
                                }
                            }
                        }
                        std::string mc; uint32_t mw = 0; bool ms = false;
                        if (!lower_expr(me, ctx, mc, mw, ms, sw) || mw == 0) return false;
                        cond_arms.push_back("((_sel & " + mask_str(sw) + ") == ((" + mc + ") & " + mask_str(sw) + "))");
                        return true;
                    };
                    if (item.match_expr && !add_match_expr(item.match_expr.get())) { ok = false; break; }
                    for (const auto& me : item.match_exprs) {
                        if (!add_match_expr(me.get())) { ok = false; break; }
                    }
                    if (ok && !item.range_exprs.empty()) {
                        if (cs->case_type != CaseType::CASE_INSIDE) {
                            ok = false;
                        } else {
                            for (const auto& rp : item.range_exprs) {
                                std::string lcpp, hcpp; uint32_t lw = 0, hw = 0; bool ls = false, hs = false;
                                if (!rp.first || !rp.second ||
                                    !lower_expr(rp.first.get(), ctx, lcpp, lw, ls, sw) || lw == 0 || lw > 64 ||
                                    !lower_expr(rp.second.get(), ctx, hcpp, hw, hs, sw) || hw == 0 || hw > 64) {
                                    ok = false; break;
                                }
                                if (ss && ls && hs) {
                                    std::string ts_e = (sw < 64) ? ("cas_sign_extend64(_sel, " + std::to_string(sw) + "U, 64U)") : "_sel";
                                    std::string ls_e = (lw < 64) ? ("cas_sign_extend64((uint64_t)(" + lcpp + "), " + std::to_string(lw) + "U, 64U)") : ("(" + lcpp + ")");
                                    std::string hs_e = (hw < 64) ? ("cas_sign_extend64((uint64_t)(" + hcpp + "), " + std::to_string(hw) + "U, 64U)") : ("(" + hcpp + ")");
                                    cond_arms.push_back("(([&]() -> bool { int64_t _ts = (int64_t)" + ts_e + ", _ls = (int64_t)" + ls_e + ", _hs = (int64_t)" + hs_e + "; return (_ls <= _ts && _ts <= _hs) || (_hs <= _ts && _ts <= _ls); }()))");
                                } else {
                                    cond_arms.push_back("(([&]() -> bool { uint64_t _su = (_sel & " + mask_str(sw) + "), _lu = ((" + lcpp + ") & " + mask_str(lw) + "), _hu = ((" + hcpp + ") & " + mask_str(hw) + "); return (_lu <= _su && _su <= _hu) || (_hu <= _su && _su <= _lu); }()))");
                                }
                            }
                        }
                    }
                    if (!ok || cond_arms.empty()) { ok = false; break; }
                    body_ss << pad << (first ? "  if (" : "  } else if (");
                    first = false;
                    for (size_t mi = 0; mi < cond_arms.size(); ++mi) {
                        if (mi > 0) body_ss << " || ";
                        body_ss << cond_arms[mi];
                    }
                    body_ss << ") {\n";
                    ctx.locals = saved_locs;
                    for (const auto& st : item.statements) {
                        if (!lower_stmt(st.get(), ctx, body_ss, indent + 2)) {
                            if (!emit_exec_stmt_fallback(st.get(), body_ss, pad + "    ")) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (!ok) break;
                }
                if (ok) {
                    for (const auto& item : cs->items) {
                        if (!item.is_default) continue;
                        body_ss << pad << (first ? "  if (true) {\n" : "  } else {\n");
                        first = false;
                        ctx.locals = saved_locs;
                        for (const auto& st : item.statements) {
                            if (!lower_stmt(st.get(), ctx, body_ss, indent + 2)) {
                                if (!emit_exec_stmt_fallback(st.get(), body_ss, pad + "    ")) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        break;
                    }
                }
                if (ok && !first) {
                    body_ss << pad << "  }\n";
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _sel = (" << scpp << ");\n";
                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                        uint32_t si = ctx.reg_stmt(stmt);
                        out << pad << "  if (_has_xz) {\n";
                        out << pad << "    _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                        out << pad << "  } else {\n";
                        out << body_ss.str();
                        out << pad << "  }\n";
                    } else {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << body_ss.str();
                    }
                    out << pad << "}\n";
                    ctx.locals = std::move(saved_locs);
                    return true;
                }
            }
            ctx.locals = std::move(saved_locs);
            ctx.read_nids.resize(sr);
            ctx.write_nids.resize(sw_sz);
            ctx.has_mem_writes = smw;
            ctx.has_unlowered_stmt = sus;
        }
        if (ctx.in_func) {
        if (auto ret = dynamic_cast<ReturnStatementNode*>(stmt)) {
            if (!ret->expr) {
                out << pad << "return _fn_ret;\n";
                return true;
            }
            std::string rcpp; uint32_t rw = 0; bool rs = false;
            if (lower_expr(ret->expr.get(), ctx, rcpp, rw, rs, ctx.func_ret_w)) {
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _rv = (" << rcpp << ") & " << mask_str(ctx.func_ret_w) << ";\n";
                out << pad << "  if (_has_xz) { _fn_xz = true; return 0ULL; }\n";
                out << pad << "  return _rv;\n";
                out << pad << "}\n";
                return true;
            }
            return false;
        }
    }

    if (!ctx.locals.empty() || !ctx.const_locals.empty() || ctx.for_fixpoint) {
        return false;
    }
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto fs = dynamic_cast<ForStatementNode*>(stmt)) {
        if (fs->condition && fs->step_stmt) {
            auto saved_locals = ctx.locals;
            size_t saved_r0 = ctx.read_nids.size(), saved_w0 = ctx.write_nids.size();
            bool saved_mw0 = ctx.has_mem_writes, saved_us0 = ctx.has_unlowered_stmt;
            std::ostringstream init_ss, step_ss, body_ss;
            bool ok = true;
            if (fs->init_stmt && !lower_stmt(fs->init_stmt.get(), ctx, init_ss, indent + 1)) ok = false;
            std::string ccpp; uint32_t cw = 0; bool cs = false;
            if (ok && !lower_expr(fs->condition.get(), ctx, ccpp, cw, cs, 0)) ok = false;
            if (ok && !lower_stmt(fs->step_stmt.get(), ctx, step_ss, indent + 2)) ok = false;
            if (ok) {
                bool saved_loop = ctx.in_cpp_loop;
                ctx.in_cpp_loop = true;
                ctx.has_unlowered_stmt = false;
                for (const auto& s : fs->body) {
                    if (!lower_stmt(s.get(), ctx, body_ss, indent + 2)) { ok = false; break; }
                }
                ctx.in_cpp_loop = saved_loop;
            }
            ctx.locals = std::move(saved_locals);
            bool loop_used_fallback = ok && ctx.has_unlowered_stmt;
            ctx.has_unlowered_stmt = saved_us0 || loop_used_fallback;
            if (ok && !loop_used_fallback) {
                out << pad << "{\n";
                out << init_ss.str();
                out << pad << "  for (uint32_t _trip = 0; _trip < 100000U; ++_trip) {\n";
                out << pad << "    bool _has_xz = false;\n";
                out << pad << "    uint64_t _c = (" << ccpp << ");\n";
                out << pad << "    if (_has_xz) return false;\n";
                out << pad << "    if (_c == 0ULL) break;\n";
                out << body_ss.str();
                out << step_ss.str();
                out << pad << "  }\n";
                out << pad << "}\n";
                return true;
            }
            std::vector<uint32_t> loop_r_tail, loop_w_tail;
            bool loop_mw = ctx.has_mem_writes, loop_us = ctx.has_unlowered_stmt;
            if (loop_used_fallback) {
                loop_r_tail.assign(ctx.read_nids.begin() + saved_r0, ctx.read_nids.end());
                loop_w_tail.assign(ctx.write_nids.begin() + saved_w0, ctx.write_nids.end());
            }
            ctx.read_nids.resize(saved_r0);
            ctx.write_nids.resize(saved_w0);
            ctx.has_mem_writes = saved_mw0;
            ctx.has_unlowered_stmt = saved_us0;
            // Fallback: compile-time unroll small constant-bound loops (<= 32 iters)
            {
                auto unwrap_single = [](StatementNode* s) -> StatementNode* {
                    while (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
                        if (blk->statements.size() != 1) return nullptr;
                        s = blk->statements[0].get();
                    }
                    return s;
                };
                StatementNode* init_s = unwrap_single(fs->init_stmt.get());
                StatementNode* step_s = unwrap_single(fs->step_stmt.get());
                std::string lvar;
                ExpressionNode* init_e = nullptr;
                if (auto vd = dynamic_cast<VarDeclStatementNode*>(init_s)) {
                    if (!vd->is_unpacked_array && !vd->is_static && vd->width <= 64 && vd->init_expr) {
                        lvar = vd->var_name;
                        init_e = vd->init_expr.get();
                    }
                } else if (auto iba = dynamic_cast<BlockingAssignNode*>(init_s)) {
                    if (iba->op == "=" && iba->lhs_targets.size() == 1 && iba->lhs_target_exprs.empty() &&
                        !iba->bit_idx && !iba->bit_lsb && iba->rhs && ctx.engine.get_net_id(ctx.scope, iba->lhs_targets[0]) == (size_t)-1) {
                        lvar = iba->lhs_targets[0];
                        init_e = iba->rhs.get();
                    }
                }
                int64_t init_v = 0, bound_v = 0, step_d = 0;
                std::string cmp_op;
                if (!lvar.empty() && init_e && eval_const_i64(init_e, ctx.engine, ctx.scope, init_v, &ctx)) {
                    if (auto cond_b = dynamic_cast<BinaryOpNode*>(fs->condition.get())) {
                        if (auto cid = dynamic_cast<IdentifierNode*>(cond_b->lhs.get())) {
                            if (cid->name == lvar &&
                                (cond_b->op == "<" || cond_b->op == "<=" || cond_b->op == ">" || cond_b->op == ">=" || cond_b->op == "!=") &&
                                eval_const_i64(cond_b->rhs.get(), ctx.engine, ctx.scope, bound_v, &ctx)) {
                                cmp_op = cond_b->op;
                            }
                        }
                    }
                    if (!cmp_op.empty()) {
                        if (auto sba = dynamic_cast<BlockingAssignNode*>(step_s)) {
                            if (sba->lhs_targets.size() == 1 && sba->lhs_targets[0] == lvar &&
                                sba->lhs_target_exprs.empty() && !sba->bit_idx && !sba->bit_lsb && sba->rhs) {
                                if (sba->op == "+=" || sba->op == "-=") {
                                    int64_t dv = 0;
                                    if (eval_const_i64(sba->rhs.get(), ctx.engine, ctx.scope, dv, &ctx)) {
                                        step_d = (sba->op == "+=") ? dv : -dv;
                                    }
                                } else if (sba->op == "=") {
                                    if (auto sb = dynamic_cast<BinaryOpNode*>(sba->rhs.get())) {
                                        if (sb->op == "+") {
                                            auto li = dynamic_cast<IdentifierNode*>(sb->lhs.get());
                                            auto ri = dynamic_cast<IdentifierNode*>(sb->rhs.get());
                                            if (li && li->name == lvar) eval_const_i64(sb->rhs.get(), ctx.engine, ctx.scope, step_d, &ctx);
                                            else if (ri && ri->name == lvar) eval_const_i64(sb->lhs.get(), ctx.engine, ctx.scope, step_d, &ctx);
                                        } else if (sb->op == "-") {
                                            auto li = dynamic_cast<IdentifierNode*>(sb->lhs.get());
                                            int64_t dv = 0;
                                            if (li && li->name == lvar && eval_const_i64(sb->rhs.get(), ctx.engine, ctx.scope, dv, &ctx)) {
                                                step_d = -dv;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                if (step_d != 0 && !cmp_op.empty()) {
                    auto cond_holds = [&](int64_t v) -> bool {
                        if (cmp_op == "<") return v < bound_v;
                        if (cmp_op == "<=") return v <= bound_v;
                        if (cmp_op == ">") return v > bound_v;
                        if (cmp_op == ">=") return v >= bound_v;
                        return v != bound_v;
                    };
                    std::vector<int64_t> iter_vals;
                    int64_t cv = init_v;
                    bool within = true;
                    while (cond_holds(cv)) {
                        if (iter_vals.size() >= 32) { within = false; break; }
                        iter_vals.push_back(cv);
                        cv += step_d;
                    }
                    if (within) {
                        auto saved_const = ctx.const_locals;
                        auto saved_locs2 = ctx.locals;
                        size_t saved_r = ctx.read_nids.size();
                        size_t saved_w = ctx.write_nids.size();
                        bool saved_mw = ctx.has_mem_writes;
                        bool saved_us = ctx.has_unlowered_stmt;
                        ctx.locals.erase(lvar);
                        std::ostringstream unroll_ss;
                        bool uok = true;
                        for (int64_t iv : iter_vals) {
                            ctx.const_locals[lvar] = iv;
                            for (const auto& s : fs->body) {
                                if (!lower_stmt(s.get(), ctx, unroll_ss, indent)) { uok = false; break; }
                            }
                            if (!uok) break;
                        }
                        ctx.const_locals = std::move(saved_const);
                        ctx.locals = std::move(saved_locs2);
                        if (uok) {
                            out << unroll_ss.str();
                            return true;
                        }
                        ctx.read_nids.resize(saved_r);
                        ctx.write_nids.resize(saved_w);
                        ctx.has_mem_writes = saved_mw;
                        ctx.has_unlowered_stmt = saved_us;
                    }
                }
                if (std::getenv("CAS_AUDIT_FALLBACK_WHY") && (ctx.scope.find("tc_sram") != std::string::npos || ctx.scope.find("perf_counters") != std::string::npos || ctx.scope.find("scoreboard") != std::string::npos)) {
                    // diagnostic removed
                }
            }
            if (loop_used_fallback) {
                ctx.read_nids.insert(ctx.read_nids.end(), loop_r_tail.begin(), loop_r_tail.end());
                ctx.write_nids.insert(ctx.write_nids.end(), loop_w_tail.begin(), loop_w_tail.end());
                ctx.has_mem_writes = loop_mw;
                ctx.has_unlowered_stmt = loop_us;
                out << pad << "{\n";
                out << init_ss.str();
                out << pad << "  for (uint32_t _trip = 0; _trip < 100000U; ++_trip) {\n";
                out << pad << "    bool _has_xz = false;\n";
                out << pad << "    uint64_t _c = (" << ccpp << ");\n";
                out << pad << "    if (_has_xz) return false;\n";
                out << pad << "    if (_c == 0ULL) break;\n";
                out << body_ss.str();
                out << step_ss.str();
                out << pad << "  }\n";
                out << pad << "}\n";
                return true;
            }
        }
        if (ctx.in_func) {
        if (auto ret = dynamic_cast<ReturnStatementNode*>(stmt)) {
            if (!ret->expr) {
                out << pad << "return _fn_ret;\n";
                return true;
            }
            std::string rcpp; uint32_t rw = 0; bool rs = false;
            if (lower_expr(ret->expr.get(), ctx, rcpp, rw, rs, ctx.func_ret_w)) {
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _rv = (" << rcpp << ") & " << mask_str(ctx.func_ret_w) << ";\n";
                out << pad << "  if (_has_xz) { _fn_xz = true; return 0ULL; }\n";
                out << pad << "  return _rv;\n";
                out << pad << "}\n";
                return true;
            }
            return false;
        }
    }

    if (!ctx.locals.empty() || !ctx.const_locals.empty() || ctx.for_fixpoint) {
        return false;
    }
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto asrt = dynamic_cast<AssertPropertyStatementNode*>(stmt)) {
        if (asrt->is_expect) return true;
        PropertyNode* pnode = asrt->inlined_property.get();
        if (!pnode && !asrt->property_name.empty()) {
            std::string full_p = ctx.scope.empty() ? asrt->property_name : (ctx.scope + "." + asrt->property_name);
            auto it1 = ctx.engine.property_defs.find(full_p);
            if (it1 != ctx.engine.property_defs.end()) pnode = it1->second.get();
            else {
                auto it2 = ctx.engine.property_defs.find(asrt->property_name);
                if (it2 != ctx.engine.property_defs.end()) pnode = it2->second.get();
            }
        }
        if (pnode && !pnode->disable_expr && pnode->imp_type == ImplicationType::NONE &&
            pnode->antecedent && asrt->pass_statements.empty()) {
            std::string cond_cpp; uint32_t cw = 0; bool cs = false;
            if (lower_expr(pnode->antecedent.get(), ctx, cond_cpp, cw, cs, 0) &&
                (!ctx.for_fixpoint || cond_cpp.find("cas_ast_leaf_u64(") == std::string::npos)) {
                size_t rst_nid = ctx.engine.get_net_id(ctx.scope, "rst_ni");
                if (rst_nid == (size_t)-1) rst_nid = ctx.engine.get_net_id(ctx.scope, "rst_n");
                bool has_rst = (rst_nid != (size_t)-1 && rst_nid < ctx.engine.netlist.size() && ctx.engine.netlist[rst_nid].width <= 64);
                std::string cmask = (cw > 0 && cw < 64) ? mask_str(cw) : "~0ULL";
                if (has_rst) {
                    if (ctx.for_fixpoint) ctx.read_nids.push_back(static_cast<uint32_t>(rst_nid));
                    out << pad << "if (!_cas_rt.nets_bval_mask[" << rst_nid << "U] && (_cas_rt.nets_u64[" << rst_nid << "U] & 1ULL)) {\n";
                } else {
                    out << pad << "{\n";
                }
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _ac = (" << cond_cpp << ") & " << cmask << ";\n";
                if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                    uint32_t si = ctx.reg_stmt(stmt);
                    out << pad << "  if (_has_xz || _ac == 0ULL) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                } else {
                    out << pad << "  if (_has_xz || _ac == 0ULL) return false;\n";
                }
                out << pad << "}\n";
                return true;
            }
        }
    }

    if (auto ma = dynamic_cast<MemAssignNode*>(stmt)) {
        if (std::getenv("CAS_AUDIT_FALLBACK_WHY") && ctx.scope.find("i_cva6_rvfi.genblk0") != std::string::npos) {
            // removed
        }
        if (!ma->has_member_select &&
            ma->intra_delay == 0 && !ma->has_intra_event && ma->addr_expr && ma->rhs) {
            std::string scoped_mem;
            if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, ma->mem_name, scoped_mem)) {
                uint32_t m_off = 0, m_w = mptr->word_width; bool m_s = false;
                bool ok_target = false;
                if (ma->member_name.empty()) {
                    ok_target = (!mptr->is_real && m_w > 0 && m_w <= 2048);
                } else {
                    std::string tname;
                    auto it1 = ctx.engine.var_to_struct_type.find(scoped_mem);
                    if (it1 != ctx.engine.var_to_struct_type.end()) tname = it1->second;
                    else {
                        auto it2 = ctx.engine.var_to_struct_type.find(ma->mem_name);
                        if (it2 != ctx.engine.var_to_struct_type.end()) tname = it2->second;
                    }
                    const PackedStructType* st = !tname.empty() ? find_struct(ctx.engine, ctx.scope, tname) : nullptr;
                    if (!st) {
                        std::string fp = ma->member_name;
                        auto dp = fp.find('.');
                        if (dp != std::string::npos) fp = fp.substr(0, dp);
                        for (const auto& pair : ctx.engine.struct_types) {
                            if (mptr->word_width > 0 && pair.second.total_width == mptr->word_width && pair.second.get_member(fp)) {
                                st = &pair.second;
                                break;
                            }
                        }
                    }
                    if (st && resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, m_off, m_w, m_s) &&
                        !mptr->is_real && m_w > 0 && m_w <= 2048) {
                        ok_target = true;
                    }
                }
                if (ok_target && m_w > 64) {
                    std::string icpp; uint32_t iw = 0; bool is = false;
                    std::vector<std::string> rwords; uint32_t rw = 0;
                    if (lower_expr(ma->addr_expr.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                        lower_wide_expr(ma->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                        ctx.has_mem_writes = true;
                        uint32_t nw = (m_w + 63U) / 64U;
                        std::string idx_i64 = (is && iw < 64)
                            ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                            : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  int64_t _idx = " << idx_i64 << ";\n";
                        out << pad << "  uint64_t _w[" << nw << "] = {\n";
                        for (uint32_t k = 0; k < nw; ++k) {
                            std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                            uint32_t cw = (k + 1 == nw && (m_w & 63U) != 0) ? (m_w & 63U) : 64U;
                            out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                        }
                        out << pad << "  };\n";
                        auto emit_wmem_w = [&](const char* pfx) {
                            const char* fn = ma->is_non_blocking
                                ? (ma->member_name.empty() ? "_cas_rt.nba_mem_words" : "_cas_rt.nba_mem_slice_words")
                                : (ma->member_name.empty() ? "_cas_rt.write_mem_words" : "_cas_rt.write_mem_slice_words");
                            if (ma->member_name.empty()) {
                                out << pfx << fn << "(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, " << m_w << "U, _w);\n";
                            } else {
                                out << pfx << fn << "(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, " << m_off << "U, " << m_w << "U, _w);\n";
                            }
                        };
                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                            uint32_t si = ctx.reg_stmt(stmt);
                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                            std::string pfx = pad + "  else ";
                            emit_wmem_w(pfx.c_str());
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            std::string pfx = pad + "  ";
                            emit_wmem_w(pfx.c_str());
                        }
                        out << pad << "}\n";
                        return true;
                    }
                }
                if (ok_target && m_w <= 64) {
                    std::string icpp; uint32_t iw = 0; bool is = false;
                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                    if (lower_expr(ma->addr_expr.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                        lower_expr(ma->rhs.get(), ctx, rcpp, rw, rs, m_w)) {
                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                        ctx.has_mem_writes = true;
                        std::string idx_i64 = (is && iw < 64)
                            ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                            : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  int64_t _idx = " << idx_i64 << ";\n";
                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(m_w) << ";\n";
                        auto emit_wmem = [&](const char* pfx) {
                            const char* fn = ma->is_non_blocking
                                ? (ma->member_name.empty() ? "_cas_rt.nba_mem_u64" : "_cas_rt.nba_mem_slice_u64")
                                : (ma->member_name.empty() ? "_cas_rt.write_mem_u64" : "_cas_rt.write_mem_slice_u64");
                            if (ma->member_name.empty()) {
                                out << pfx << fn << "(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                            } else {
                                out << pfx << fn << "(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, " << m_off << "U, " << m_w << "U, _v);\n";
                            }
                        };
                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                            uint32_t si = ctx.reg_stmt(stmt);
                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                            std::string pfx = pad + "  else ";
                            emit_wmem(pfx.c_str());
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            std::string pfx = pad + "  ";
                            emit_wmem(pfx.c_str());
                        }
                        out << pad << "}\n";
                        return true;
                    }
                }
            } else if (!ctx.locals.count(ma->mem_name) && !ctx.const_locals.count(ma->mem_name)) {
                size_t raw_nid = ctx.engine.get_net_id(ctx.scope, ma->mem_name);
                if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                    size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                    const auto& net = ctx.engine.netlist[nid];
                    const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, ma->mem_name);
                    if (!net.has_procedural_assign && net.width > 0 && vdm && !vdm->dimensions.empty() &&
                        net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                        uint32_t d1_width = net.width;
                        int64_t base_low = 0, dim0_right = 0;
                        bool is_asc0 = false;
                        {
                            base_low = vdm->dimensions[0].low();
                            if (vdm->dimensions[0].left < vdm->dimensions[0].right) {
                                is_asc0 = true;
                                dim0_right = vdm->dimensions[0].right;
                            }
                            if (vdm->dimensions.size() > 1) {
                                uint32_t dw = 1;
                                for (size_t di = 1; di < vdm->dimensions.size(); ++di) {
                                    int64_t sz = vdm->dimensions[di].size();
                                    if (sz > 0) dw *= static_cast<uint32_t>(sz);
                                }
                                if (vdm->dimensions[0].size() > 0) {
                                    uint32_t by_tot = static_cast<uint32_t>(net.width / vdm->dimensions[0].size());
                                    if (by_tot > dw && (net.width % vdm->dimensions[0].size() == 0)) dw = by_tot;
                                }
                                d1_width = dw;
                            } else if (vdm->dimensions[0].size() > 0) {
                                d1_width = static_cast<uint32_t>(net.width / vdm->dimensions[0].size());
                            }
                        }
                        const PackedStructType* st = !net.type_name.empty() ? find_struct(ctx.engine, ctx.scope, net.type_name) : nullptr;
                        if (!st) {
                            std::string tname;
                            std::string scoped_v = ctx.scope.empty() ? ma->mem_name : (ctx.scope + "." + ma->mem_name);
                            auto it1 = ctx.engine.var_to_struct_type.find(scoped_v);
                            if (it1 != ctx.engine.var_to_struct_type.end()) tname = it1->second;
                            else {
                                auto it2 = ctx.engine.var_to_struct_type.find(ma->mem_name);
                                if (it2 != ctx.engine.var_to_struct_type.end()) tname = it2->second;
                            }
                            if (!tname.empty()) st = find_struct(ctx.engine, ctx.scope, tname);
                        }
                        if (st && st->total_width > 0 && (d1_width <= 1 || d1_width < st->total_width)) {
                            d1_width = st->total_width;
                        }
                        int64_t addr_v = 0;
                        if (eval_const_i64(ma->addr_expr.get(), ctx.engine, ctx.scope, addr_v, &ctx)) {
                            int64_t elem_idx = is_asc0 ? (dim0_right - addr_v) : ((base_low != 0 && addr_v >= base_low) ? (addr_v - base_low) : addr_v);
                            if (elem_idx >= 0 && d1_width > 0 && static_cast<uint64_t>(elem_idx + 1) * d1_width <= net.width) {
                                uint32_t off = static_cast<uint32_t>(elem_idx) * d1_width;
                                uint32_t sw = d1_width;
                                bool sub_ok = true;
                                if (!ma->member_name.empty()) {
                                    sub_ok = false;
                                    if (st && !ma->has_member_select) {
                                        uint32_t m_off = 0, m_w = 0; bool m_s = false;
                                        if (resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, m_off, m_w, m_s) &&
                                            m_w > 0 && m_off + m_w <= d1_width) {
                                            off += m_off;
                                            sw = m_w;
                                            sub_ok = true;
                                        }
                                    }
                                } else if (ma->has_member_select) {
                                    sub_ok = false;
                                    if (ma->member_msb_expr) {
                                        VariableDimMetadata sub_vdm;
                                        const VariableDimMetadata* sv = nullptr;
                                        if (vdm && vdm->dimensions.size() >= 2) {
                                            sub_vdm.dimensions.assign(vdm->dimensions.begin() + 1, vdm->dimensions.end());
                                            sv = &sub_vdm;
                                        }
                                        uint32_t m_off = 0, m_w = 0;
                                        bool is_minus_c = (ma->is_indexed_part_select && !ma->is_plus_colon);
                                        if (resolve_const_slice(ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                                                ma->member_lsb_expr != nullptr, ma->is_plus_colon, is_minus_c,
                                                                sv, d1_width, ctx.engine, ctx.scope, m_off, m_w, &ctx) &&
                                            m_w > 0 && m_off + m_w <= d1_width) {
                                            off += m_off;
                                            sw = m_w;
                                            sub_ok = true;
                                        }
                                    }
                                }
                                if (sub_ok && sw > 0 && sw <= 64) {
                                    std::string rcpp; uint32_t rw = 0; bool rs = false;
                                    if (lower_expr(ma->rhs.get(), ctx, rcpp, rw, rs, sw)) {
                                        if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                        else ctx.has_mem_writes = true;
                                        out << pad << "{\n";
                                        out << pad << "  bool _has_xz = false;\n";
                                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                                        if (ma->is_non_blocking) {
                                            if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                                uint32_t si = ctx.reg_stmt(stmt);
                                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                                out << pad << "  else cas_inline_nba_slice_u64(_eng, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                            } else {
                                                out << pad << "  if (_has_xz) return false;\n";
                                                out << pad << "  cas_inline_nba_slice_u64(_eng, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                            }
                                            out << pad << "}\n";
                                            return true;
                                        } else {
                                            std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                                            : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                                            if (ctx.for_fixpoint && net.width <= 2048) {
                                                out << pad << "  if (_has_xz) return false;\n";
                                                if (net.width <= 64) out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                                else out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                            } else if (ctx.locals.empty() && ctx.const_locals.empty()) {
                                                uint32_t si = ctx.reg_stmt(stmt);
                                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                                out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                            } else {
                                                out << pad << "  if (_has_xz) return false;\n";
                                                out << pad << "  " << wfn << "(_eng, " << nid << "U, " << off << "U, " << sw << "U, _v);\n";
                                            }
                                            out << pad << "}\n";
                                            return true;
                                        }
                                    }
                                } else if (sub_ok && sw > 64 && sw <= 2048 && !ma->is_non_blocking &&
                                           !dynamic_cast<UnpackedConcatNode*>(ma->rhs.get())) {
                                    std::vector<std::string> rwords; uint32_t rw = 0;
                                    if (lower_wide_expr(ma->rhs.get(), ctx, rwords, rw) && !rwords.empty()) {
                                        uint32_t nw = (sw + 63U) / 64U;
                                        if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                        else ctx.has_mem_writes = true;
                                        out << pad << "{\n";
                                        out << pad << "  bool _has_xz = false;\n";
                                        out << pad << "  uint64_t _w[" << nw << "] = {\n";
                                        for (uint32_t k = 0; k < nw; ++k) {
                                            std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
                                            uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                                            out << pad << "    ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
                                        }
                                        out << pad << "  };\n";
                                        const char* wfn = (net.width <= 2048) ? "cas_inline_write_wide_words" : "_cas_rt.write_wide_words";
                                        if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                            uint32_t si = ctx.reg_stmt(stmt);
                                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                            out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << off << "U, " << sw << "U, _w);\n";
                                        } else {
                                            out << pad << "  if (_has_xz) return false;\n";
                                            out << pad << "  " << wfn << "(_eng, " << nid << "U, " << off << "U, " << sw << "U, _w);\n";
                                        }
                                        out << pad << "}\n";
                                        return true;
                                    }
                                }
                            }
                        } else if (!ma->has_member_select && !ma->is_non_blocking &&
                                   d1_width > 0 && !ctx.for_fixpoint) {
                            uint32_t dyn_off = 0, dyn_w = d1_width;
                            bool dyn_ok = ma->member_name.empty();
                            if (!ma->member_name.empty() && st) {
                                bool m_s = false;
                                if (resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, dyn_off, dyn_w, m_s) &&
                                    dyn_w > 0 && dyn_off + dyn_w <= d1_width) {
                                    dyn_ok = true;
                                }
                            }
                            if (dyn_ok && dyn_w > 0 && dyn_w <= 64) {
                                std::string icpp; uint32_t iw = 0; bool is = false;
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (lower_expr(ma->addr_expr.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                                    lower_expr(ma->rhs.get(), ctx, rcpp, rw, rs, dyn_w)) {
                                    if (net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    else ctx.has_mem_writes = true;
                                    std::string wfn = (net.width <= 64) ? "cas_inline_write_slice_u64"
                                                    : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64");
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  int64_t _raw_idx = (int64_t)(uint64_t)((" << icpp << ") & " << mask_str(iw) << ");\n";
                                    if (is_asc0) {
                                        out << pad << "  int64_t _elem_idx = " << dim0_right << "LL - _raw_idx;\n";
                                    } else if (base_low != 0) {
                                        out << pad << "  int64_t _elem_idx = (_raw_idx >= " << base_low << "LL) ? (_raw_idx - " << base_low << "LL) : _raw_idx;\n";
                                    } else {
                                        out << pad << "  int64_t _elem_idx = _raw_idx;\n";
                                    }
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(dyn_w) << ";\n";
                                    out << pad << "  if (_has_xz) return false;\n";
                                    out << pad << "  if (_elem_idx >= 0) {\n";
                                    out << pad << "    uint64_t _off = (uint64_t)_elem_idx * " << d1_width << "ULL + " << dyn_off << "ULL;\n";
                                    out << pad << "    if (_off + " << dyn_w << "ULL <= " << net.width << "ULL) "
                                        << wfn << "(_eng, " << nid << "U, (uint32_t)_off, " << dyn_w << "U, _v);\n";
                                    out << pad << "  }\n";
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        }
                    }
                } else if (auto dot_p = ma->mem_name.find('.'); dot_p != std::string::npos) {
                    std::string base_var = ma->mem_name.substr(0, dot_p);
                    std::string arr_mem = ma->mem_name.substr(dot_p + 1);
                    size_t braw = ctx.engine.get_net_id(ctx.scope, base_var);
                    if (braw != (size_t)-1 && braw < ctx.engine.netlist.size()) {
                        size_t nid = ctx.engine.get_canonical_net_id(braw);
                        const auto& net = ctx.engine.netlist[nid];
                        uint32_t arr_off = 0, arr_w = 0; bool arr_s = false;
                        if (!net.has_procedural_assign && net.width > 0 &&
                            net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string" &&
                            resolve_member_on_net(ctx.engine, ctx.scope, base_var, net.type_name, net.width,
                                                  arr_mem, ma->addr_expr.get(), false, nullptr, nullptr,
                                                  false, false, false, arr_off, arr_w, arr_s, &ctx, true, true) &&
                            arr_w > 0) {
                            uint32_t sub_off = 0, sub_w = arr_w; bool sub_s = false;
                            bool sub_ok = ma->member_name.empty();
                            if (!ma->member_name.empty()) {
                                std::string fp = ma->member_name;
                                auto dp2 = fp.find('.');
                                if (dp2 != std::string::npos) fp = fp.substr(0, dp2);
                                for (const auto& pair : ctx.engine.struct_types) {
                                    if (pair.second.total_width == arr_w && pair.second.get_member(fp)) {
                                        if (resolve_nested_member(ctx.engine, ctx.scope, &pair.second, ma->member_name, sub_off, sub_w, sub_s) &&
                                            sub_w > 0 && sub_off + sub_w <= arr_w) {
                                            sub_ok = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (sub_ok && sub_w > 0 && sub_w <= 64 && arr_off + sub_off + sub_w <= net.width) {
                                uint32_t final_off = arr_off + sub_off;
                                if (ma->is_non_blocking && net.width > 2048) {
                                    std::vector<std::string> ra, rb; uint32_t rw4 = 0;
                                    if (lower_wide_expr_4s(ma->rhs.get(), ctx, ra, rb, rw4, sub_w) && !ra.empty()) {
                                        ctx.has_mem_writes = true;
                                        out << pad << "_cas_rt.nba_net_slice_4s(_eng, " << nid << "U, " << final_off << "U, " << sub_w << "U, (" << ra[0] << "), (" << rb[0] << "));\n";
                                        return true;
                                    }
                                }
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                if (lower_expr(ma->rhs.get(), ctx, rcpp, rw, rs, sub_w)) {
                                    if (!ma->is_non_blocking && net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    else ctx.has_mem_writes = true;
                                    std::string wfn = ma->is_non_blocking
                                        ? "cas_inline_nba_slice_u64"
                                        : ((net.width <= 64) ? "cas_inline_write_slice_u64"
                                                             : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64"));
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sub_w) << ";\n";
                                    if (ctx.for_fixpoint && !ma->is_non_blocking && net.width <= 2048) {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        if (net.width <= 64) out << pad << "  cas_fp_write_slice_u64(nets, " << nid << "U, " << final_off << "U, " << sub_w << "U, _v);\n";
                                        else out << pad << "  cas_write_wide_slice_u64(_eng, " << nid << "U, " << final_off << "U, " << sub_w << "U, _v);\n";
                                    } else if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else " << wfn << "(_eng, " << nid << "U, " << final_off << "U, " << sub_w << "U, _v);\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  " << wfn << "(_eng, " << nid << "U, " << final_off << "U, " << sub_w << "U, _v);\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        } else if (!net.has_procedural_assign && net.width > 0 &&
                                   net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                            const PackedStructType* st = !net.type_name.empty() ? find_struct(ctx.engine, ctx.scope, net.type_name) : nullptr;
                            if (!st && !net.type_name.empty()) {
                                st = ctx.engine.evaluator.get_expr_eval().find_struct_type_by_member(net.type_name, arr_mem, net.width, ctx.scope);
                            }
                            const StructMember* sm_arr = (st && st->total_width == net.width && arr_mem.find('.') == std::string::npos)
                                                           ? st->get_member(arr_mem) : nullptr;
                            if (sm_arr && sm_arr->elem_width > 0 && sm_arr->width > sm_arr->elem_width &&
                                sm_arr->width % sm_arr->elem_width == 0) {
                                uint32_t base_off = sm_arr->offset;
                                uint32_t elem_w = sm_arr->elem_width;
                                uint32_t num_elems = sm_arr->width / elem_w;
                                uint32_t sub_off = 0, sub_w = elem_w; bool sub_s = false;
                                bool sub_ok = ma->member_name.empty();
                                if (!ma->member_name.empty()) {
                                    std::string fp = ma->member_name;
                                    auto dp2 = fp.find('.');
                                    if (dp2 != std::string::npos) fp = fp.substr(0, dp2);
                                    for (const auto& pair : ctx.engine.struct_types) {
                                        if (pair.second.total_width == elem_w && pair.second.get_member(fp)) {
                                            if (resolve_nested_member(ctx.engine, ctx.scope, &pair.second, ma->member_name, sub_off, sub_w, sub_s) &&
                                                sub_w > 0 && sub_off + sub_w <= elem_w) {
                                                sub_ok = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                std::string icpp; uint32_t iw = 0; bool is = false;
                                std::string rcpp; uint32_t rw = 0; bool rs = false;
                                bool aok = lower_expr(ma->addr_expr.get(), ctx, icpp, iw, is, 32) && iw > 0;
                                bool rok = aok && lower_expr(ma->rhs.get(), ctx, rcpp, rw, rs, sub_w);
                                if (sub_ok && sub_w > 0 && sub_w <= 64 && aok && rok) {
                                    if (!ma->is_non_blocking && net.width <= 2048) ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    else ctx.has_mem_writes = true;
                                    std::string wfn = ma->is_non_blocking
                                        ? "cas_inline_nba_slice_u64"
                                        : ((net.width <= 64) ? "cas_inline_write_slice_u64"
                                                             : (net.width <= 2048 ? "cas_write_wide_slice_u64" : "_cas_rt.write_net_slice_u64"));
                                    bool asc = (sm_arr->msb < sm_arr->lsb);
                                    int64_t lsb_v = sm_arr->lsb;
                                    std::string idx_expr = is
                                        ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                                        : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")");
                                    out << pad << "{\n";
                                    out << pad << "  bool _has_xz = false;\n";
                                    out << pad << "  int64_t _raw_idx = " << idx_expr << ";\n";
                                    out << pad << "  int64_t _rel = " << (asc ? ("(" + std::to_string(lsb_v) + "LL - _raw_idx)") : ("(_raw_idx - " + std::to_string(lsb_v) + "LL)")) << ";\n";
                                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sub_w) << ";\n";
                                    if (ctx.locals.empty() && ctx.const_locals.empty() && !ctx.for_fixpoint) {
                                        uint32_t si = ctx.reg_stmt(stmt);
                                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                        out << pad << "  else if (_rel >= 0 && _rel < " << num_elems << "LL) {\n";
                                        out << pad << "    uint32_t _off = (uint32_t)(" << base_off << "ULL + (uint64_t)_rel * " << elem_w << "ULL + " << sub_off << "ULL);\n";
                                        out << pad << "    if (_off + " << sub_w << "U <= " << net.width << "U) " << wfn << "(_eng, " << nid << "U, _off, " << sub_w << "U, _v);\n";
                                        out << pad << "  }\n";
                                    } else {
                                        out << pad << "  if (_has_xz) return false;\n";
                                        out << pad << "  if (_rel >= 0 && _rel < " << num_elems << "LL) {\n";
                                        out << pad << "    uint32_t _off = (uint32_t)(" << base_off << "ULL + (uint64_t)_rel * " << elem_w << "ULL + " << sub_off << "ULL);\n";
                                        out << pad << "    if (_off + " << sub_w << "U <= " << net.width << "U) " << wfn << "(_eng, " << nid << "U, _off, " << sub_w << "U, _v);\n";
                                        out << pad << "  }\n";
                                    }
                                    out << pad << "}\n";
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (ctx.in_func) {
        if (auto ret = dynamic_cast<ReturnStatementNode*>(stmt)) {
            if (!ret->expr) {
                out << pad << "return _fn_ret;\n";
                return true;
            }
            std::string rcpp; uint32_t rw = 0; bool rs = false;
            if (lower_expr(ret->expr.get(), ctx, rcpp, rw, rs, ctx.func_ret_w)) {
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _rv = (" << rcpp << ") & " << mask_str(ctx.func_ret_w) << ";\n";
                out << pad << "  if (_has_xz) { _fn_xz = true; return 0ULL; }\n";
                out << pad << "  return _rv;\n";
                out << pad << "}\n";
                return true;
            }
            return false;
        }
    }

    if (dynamic_cast<BreakStatementNode*>(stmt)) {
        if (ctx.in_cpp_loop) {
            out << pad << "break;\n";
            return true;
        }
        return false;
    }

    if (auto tc = dynamic_cast<TaskCallNode*>(stmt)) {
        if (ctx.locals.empty() && !ctx.for_fixpoint && !ctx.in_func) {
            ctx.has_unlowered_stmt = true;
            uint32_t si = ctx.reg_stmt(stmt);
            for (const auto& kv : ctx.const_locals) {
                out << pad << "_cas_rt.set_local_u64(_eng, \"" << kv.first << "\", 32U, "
                    << static_cast<uint64_t>(kv.second) << "ULL, true, \"\");\n";
            }
            out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
            return true;
        }
    }

    if (!ctx.locals.empty() || !ctx.const_locals.empty() || ctx.for_fixpoint) {
        return false;
    }
    ctx.has_unlowered_stmt = true;
    uint32_t si = ctx.reg_stmt(stmt);
    out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
    return true;
}

void AstNativeCodeGen::emit_ast_runtime_header(std::ostream& out) {
    out << "typedef void (*NativeAstEvalFn)(void*, void*);\n";
    out << "struct CasAstRuntime {\n";
    out << "    void* eng;\n";
    out << "    uint64_t* nets_u64;\n";
    out << "    const uint64_t* nets_bval;\n";
    out << "    const uint8_t* nets_bval_mask;\n";
    out << "    const uint64_t* wide_aval;\n";
    out << "    const uint64_t* wide_bval;\n";
    out << "    const uint32_t* wide_slot;\n";
    out << "    size_t wide_words;\n";
    out << "    void* const* exprs;\n";
    out << "    void* const* stmts;\n";
    out << "    const char* const* scopes;\n";
    out << "    uint64_t (*eval_expr_u64)(void*, void*, const char*, uint64_t*, uint32_t*);\n";
    out << "    void (*write_net_u64)(void*, uint32_t, uint64_t);\n";
    out << "    void (*write_net_slice_u64)(void*, uint32_t, uint32_t, uint32_t, uint64_t);\n";
    out << "    void (*exec_stmt)(void*, void*, void*);\n";
    out << "    void (*eval_rca_ast)(void*, void*);\n";
    out << "    void (*write_wide_fill)(void*, uint32_t, uint64_t);\n";
    out << "    void (*copy_wide_net)(void*, uint32_t, uint32_t);\n";
    out << "    void (*write_wide_words)(void*, uint32_t, uint32_t, uint32_t, const uint64_t*);\n";
    out << "    uint64_t (*read_huge_slice_u64)(void*, uint32_t, uint32_t, uint32_t, uint64_t*);\n";
    out << "    void (*write_huge_slice_4s)(void*, uint32_t, uint32_t, uint32_t, const uint64_t*, const uint64_t*);\n";
    out << "    void (*write_net_slice_4s)(void*, uint32_t, uint32_t, uint32_t, uint64_t, uint64_t);\n";
    out << "    void* const* mems;\n";
    out << "    const char* const* mem_names;\n";
    out << "    uint64_t (*read_mem_u64)(void*, void*, int64_t, uint64_t*);\n";
    out << "    uint64_t (*read_mem_word)(void*, int64_t, uint32_t, uint64_t*);\n";
    out << "    void (*write_mem_u64)(void*, void*, const char*, int64_t, uint64_t);\n";
    out << "    void (*write_mem_slice_u64)(void*, void*, const char*, int64_t, uint32_t, uint32_t, uint64_t);\n";
    out << "    void (*write_mem_words)(void*, void*, const char*, int64_t, uint32_t, const uint64_t*);\n";
    out << "    void (*write_mem_slice_words)(void*, void*, const char*, int64_t, uint32_t, uint32_t, const uint64_t*);\n";
    out << "    void (*copy_mem)(void*, void*, const char*, void*);\n";
    out << "    void (*fill_mem)(void*, void*, const char*, uint64_t);\n";
    out << "    void (*copy_huge_slice)(void*, uint32_t, uint32_t, uint32_t, uint32_t);\n";
    out << "    void (*nba_net_u64)(void*, uint32_t, uint64_t);\n";
    out << "    void (*nba_net_slice_u64)(void*, uint32_t, uint32_t, uint32_t, uint64_t);\n";
    out << "    void (*nba_net_slice_4s)(void*, uint32_t, uint32_t, uint32_t, uint64_t, uint64_t);\n";
    out << "    void (*nba_wide_fill)(void*, uint32_t, uint64_t);\n";
    out << "    void (*nba_copy_wide_net)(void*, uint32_t, uint32_t);\n";
    out << "    void (*nba_wide_words)(void*, uint32_t, uint32_t, uint32_t, const uint64_t*);\n";
    out << "    void (*nba_wide_words_4s)(void*, uint32_t, uint32_t, uint32_t, const uint64_t*, const uint64_t*);\n";
    out << "    void (*nba_mem_u64)(void*, void*, const char*, int64_t, uint64_t);\n";
    out << "    void (*nba_mem_slice_u64)(void*, void*, const char*, int64_t, uint32_t, uint32_t, uint64_t);\n";
    out << "    void (*nba_mem_words)(void*, void*, const char*, int64_t, uint32_t, const uint64_t*);\n";
    out << "    void (*nba_mem_slice_words)(void*, void*, const char*, int64_t, uint32_t, uint32_t, const uint64_t*);\n";
    out << "    void (*sync_fp_nets)(void*, const uint64_t*, const uint32_t*, size_t);\n";
    out << "    void (*copy_from_huge_slice)(void*, uint32_t, uint32_t, uint32_t, uint32_t);\n";
    out << "    bool (*enter_proc_ctx)(void*, uint32_t);\n";
    out << "    void (*exit_proc_ctx)(void*, uint32_t, bool);\n";
    out << "    void (*set_local_u64)(void*, const char*, uint32_t, uint64_t, bool, const char*);\n";
    out << "    uint64_t (*get_local_u64)(void*, const char*, uint64_t, bool*);\n";
    out << "    void (*exec_proc)(void*, void*);\n";
    out << "    void (*push_local_frame)(void*);\n";
    out << "    void (*pop_local_frame)(void*);\n";
    out << "    const uint32_t* nba_queued_gen;\n";
    out << "    const uint32_t* nba_gen_ptr;\n";
    out << "};\n";
    out << "extern CasAstRuntime _cas_rt;\n";
    out << "static inline uint64_t cas_ast_leaf_u64(void* eng, uint32_t ei, uint32_t si, bool& has_xz) {\n";
    out << "    uint64_t b = 0; uint32_t w = 0;\n";
    out << "    uint64_t v = _cas_rt.eval_expr_u64(eng, _cas_rt.exprs[ei], _cas_rt.scopes[si], &b, &w);\n";
    out << "    if (b != 0ULL || w > 64U) { has_xz = true; return 0ULL; }\n";
    out << "    return v;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_wide_slice_u64(uint32_t nid, uint32_t lsb, uint32_t w, bool& has_xz) {\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    if (slot == 0xFFFFFFFFU) { has_xz = true; return 0ULL; }\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    uint32_t word_idx = lsb >> 6U;\n";
    out << "    uint32_t bit_off = lsb & 63U;\n";
    out << "    if (!_cas_rt.wide_aval || base + word_idx >= _cas_rt.wide_words) { has_xz = true; return 0ULL; }\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t aval = _cas_rt.wide_aval[base + word_idx] >> bit_off;\n";
    out << "    uint64_t bval = _cas_rt.wide_bval[base + word_idx] >> bit_off;\n";
    out << "    if (bit_off + w > 64U) {\n";
    out << "        if (base + word_idx + 1U >= _cas_rt.wide_words) { has_xz = true; return 0ULL; }\n";
    out << "        uint32_t sh = 64U - bit_off;\n";
    out << "        aval |= (_cas_rt.wide_aval[base + word_idx + 1U] << sh);\n";
    out << "        bval |= (_cas_rt.wide_bval[base + word_idx + 1U] << sh);\n";
    out << "    }\n";
    out << "    if ((bval & mask) != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return aval & mask;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_huge_slice_u64(uint32_t nid, uint32_t lsb, uint32_t w, bool& has_xz) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    uint64_t a = _cas_rt.read_huge_slice_u64(_cas_rt.eng, nid, lsb, w, &b);\n";
    out << "    if (b != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return a;\n";
    out << "}\n";
    out << "static inline void cas_inline_write_u64(void* eng, uint32_t nid, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    if (!_cas_rt.nets_bval_mask[nid] && (_cas_rt.nets_u64[nid] & mask) == v) return;\n";
    out << "    _cas_rt.write_net_u64(eng, nid, v);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_u64(void* eng, uint32_t nid, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    if (!_cas_rt.nets_bval_mask[nid] && (_cas_rt.nets_u64[nid] & mask) == v &&\n";
    out << "        _cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) return;\n";
    out << "    _cas_rt.nba_net_u64(eng, nid, v);\n";
    out << "}\n";
    out << "static inline void cas_inline_write_4s(void* eng, uint32_t nid, uint32_t w, uint64_t aval, uint64_t bval) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t a = aval & mask, b = bval & mask;\n";
    out << "    if ((_cas_rt.nets_u64[nid] & mask) == a && (_cas_rt.nets_bval[nid] & mask) == b) return;\n";
    out << "    _cas_rt.write_net_slice_4s(eng, nid, 0U, w, a, b);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_4s(void* eng, uint32_t nid, uint32_t w, uint64_t aval, uint64_t bval) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t a = aval & mask, b = bval & mask;\n";
    out << "    if ((_cas_rt.nets_u64[nid] & mask) == a && (_cas_rt.nets_bval[nid] & mask) == b &&\n";
    out << "        _cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) return;\n";
    out << "    _cas_rt.nba_net_slice_4s(eng, nid, 0U, w, a, b);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_slice_4s(void* eng, uint32_t nid, uint32_t lsb, uint32_t w, uint64_t aval, uint64_t bval) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t a = aval & mask, b = bval & mask;\n";
    out << "    if (_cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) {\n";
    out << "        if (lsb + w <= 64U) {\n";
    out << "            if (((_cas_rt.nets_u64[nid] >> lsb) & mask) == a && ((_cas_rt.nets_bval[nid] >> lsb) & mask) == b) return;\n";
    out << "        } else {\n";
    out << "            uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "            size_t base = (size_t)slot * 32ULL;\n";
    out << "            uint32_t word_idx = lsb >> 6U;\n";
    out << "            uint32_t bit_off = lsb & 63U;\n";
    out << "            if (slot != 0xFFFFFFFFU && _cas_rt.wide_aval && _cas_rt.wide_bval && base + word_idx < _cas_rt.wide_words) {\n";
    out << "                uint64_t cur = _cas_rt.wide_aval[base + word_idx] >> bit_off;\n";
    out << "                uint64_t bcur = _cas_rt.wide_bval[base + word_idx] >> bit_off;\n";
    out << "                bool ok = true;\n";
    out << "                if (bit_off + w > 64U) {\n";
    out << "                    if (base + word_idx + 1U < _cas_rt.wide_words) {\n";
    out << "                        cur |= _cas_rt.wide_aval[base + word_idx + 1U] << (64U - bit_off);\n";
    out << "                        bcur |= _cas_rt.wide_bval[base + word_idx + 1U] << (64U - bit_off);\n";
    out << "                    } else ok = false;\n";
    out << "                }\n";
    out << "                if (ok && (cur & mask) == a && (bcur & mask) == b) return;\n";
    out << "            }\n";
    out << "        }\n";
    out << "    }\n";
    out << "    _cas_rt.nba_net_slice_4s(eng, nid, lsb, w, a, b);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_slice_u64(void* eng, uint32_t nid, uint32_t lsb, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    if (_cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) {\n";
    out << "        if (!_cas_rt.nets_bval_mask[nid] && lsb + w <= 64U) {\n";
    out << "            if (((_cas_rt.nets_u64[nid] >> lsb) & mask) == v) return;\n";
    out << "        } else {\n";
    out << "            uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "            size_t base = (size_t)slot * 32ULL;\n";
    out << "            uint32_t word_idx = lsb >> 6U;\n";
    out << "            uint32_t bit_off = lsb & 63U;\n";
    out << "            if (slot != 0xFFFFFFFFU && _cas_rt.wide_aval && _cas_rt.wide_bval && base + word_idx < _cas_rt.wide_words) {\n";
    out << "                uint64_t cur = _cas_rt.wide_aval[base + word_idx] >> bit_off;\n";
    out << "                uint64_t bcur = _cas_rt.wide_bval[base + word_idx] >> bit_off;\n";
    out << "                bool ok = true;\n";
    out << "                if (bit_off + w > 64U) {\n";
    out << "                    if (base + word_idx + 1U < _cas_rt.wide_words) {\n";
    out << "                        cur |= _cas_rt.wide_aval[base + word_idx + 1U] << (64U - bit_off);\n";
    out << "                        bcur |= _cas_rt.wide_bval[base + word_idx + 1U] << (64U - bit_off);\n";
    out << "                    } else ok = false;\n";
    out << "                }\n";
    out << "                if (ok && (bcur & mask) == 0ULL && (cur & mask) == v) return;\n";
    out << "            }\n";
    out << "        }\n";
    out << "    }\n";
    out << "    _cas_rt.nba_net_slice_u64(eng, nid, lsb, w, v);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_wide_words(void* eng, uint32_t nid, uint32_t w, const uint64_t* words) {\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    uint32_t nw = (w + 63U) >> 6U;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    if (slot != 0xFFFFFFFFU && nw <= 32U && _cas_rt.wide_aval && _cas_rt.wide_bval && base + nw <= _cas_rt.wide_words &&\n";
    out << "        _cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) {\n";
    out << "        bool same = true;\n";
    out << "        for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "            uint64_t m = (k + 1U == nw && (w & 63U) != 0U) ? ((1ULL << (w & 63U)) - 1ULL) : ~0ULL;\n";
    out << "            if ((_cas_rt.wide_bval[base + k] & m) != 0ULL || (_cas_rt.wide_aval[base + k] & m) != (words[k] & m)) {\n";
    out << "                same = false; break;\n";
    out << "            }\n";
    out << "        }\n";
    out << "        if (same) return;\n";
    out << "    }\n";
    out << "    _cas_rt.nba_wide_words(eng, nid, 0U, w, words);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_wide_fill(void* eng, uint32_t nid, uint32_t w, uint64_t fw) {\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    uint32_t nw = (w + 63U) >> 6U;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    if (slot != 0xFFFFFFFFU && nw <= 32U && _cas_rt.wide_aval && _cas_rt.wide_bval && base + nw <= _cas_rt.wide_words &&\n";
    out << "        _cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) {\n";
    out << "        bool same = true;\n";
    out << "        for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "            uint64_t m = (k + 1U == nw && (w & 63U) != 0U) ? ((1ULL << (w & 63U)) - 1ULL) : ~0ULL;\n";
    out << "            if ((_cas_rt.wide_bval[base + k] & m) != 0ULL || (_cas_rt.wide_aval[base + k] & m) != (fw & m)) {\n";
    out << "                same = false; break;\n";
    out << "            }\n";
    out << "        }\n";
    out << "        if (same) return;\n";
    out << "    }\n";
    out << "    _cas_rt.nba_wide_fill(eng, nid, fw);\n";
    out << "}\n";
    out << "static inline void cas_inline_nba_copy_wide_net(void* eng, uint32_t nid, uint32_t snid, uint32_t w) {\n";
    out << "    uint32_t dslot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    uint32_t sslot = _cas_rt.wide_slot ? _cas_rt.wide_slot[snid] : 0xFFFFFFFFU;\n";
    out << "    uint32_t nw = (w + 63U) >> 6U;\n";
    out << "    size_t dbase = (size_t)dslot * 32ULL;\n";
    out << "    size_t sbase = (size_t)sslot * 32ULL;\n";
    out << "    if (dslot != 0xFFFFFFFFU && sslot != 0xFFFFFFFFU && nw <= 32U && _cas_rt.wide_aval && _cas_rt.wide_bval &&\n";
    out << "        dbase + nw <= _cas_rt.wide_words && sbase + nw <= _cas_rt.wide_words &&\n";
    out << "        _cas_rt.nba_queued_gen && _cas_rt.nba_gen_ptr && _cas_rt.nba_queued_gen[nid] != *_cas_rt.nba_gen_ptr) {\n";
    out << "        bool same = true;\n";
    out << "        for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "            uint64_t m = (k + 1U == nw && (w & 63U) != 0U) ? ((1ULL << (w & 63U)) - 1ULL) : ~0ULL;\n";
    out << "            if ((_cas_rt.wide_aval[dbase + k] & m) != (_cas_rt.wide_aval[sbase + k] & m) ||\n";
    out << "                (_cas_rt.wide_bval[dbase + k] & m) != (_cas_rt.wide_bval[sbase + k] & m)) {\n";
    out << "                same = false; break;\n";
    out << "            }\n";
    out << "        }\n";
    out << "        if (same) return;\n";
    out << "    }\n";
    out << "    _cas_rt.nba_copy_wide_net(eng, nid, snid);\n";
    out << "}\n";
    out << "static inline void cas_inline_write_slice_u64(void* eng, uint32_t nid, uint32_t lsb, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    if (!_cas_rt.nets_bval_mask[nid]) {\n";
    out << "        uint64_t cur = _cas_rt.nets_u64[nid];\n";
    out << "        uint64_t nval = (cur & ~(mask << lsb)) | (v << lsb);\n";
    out << "        if (nval == cur) return;\n";
    out << "    }\n";
    out << "    _cas_rt.write_net_slice_u64(eng, nid, lsb, w, v);\n";
    out << "}\n";
    out << "static inline void cas_write_wide_slice_u64(void* eng, uint32_t nid, uint32_t lsb, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    uint32_t word_idx = lsb >> 6U;\n";
    out << "    uint32_t bit_off = lsb & 63U;\n";
    out << "    if (slot != 0xFFFFFFFFU && _cas_rt.wide_aval && _cas_rt.wide_bval && base + word_idx < _cas_rt.wide_words) {\n";
    out << "        uint64_t cur = _cas_rt.wide_aval[base + word_idx] >> bit_off;\n";
    out << "        uint64_t bcur = _cas_rt.wide_bval[base + word_idx] >> bit_off;\n";
    out << "        bool ok = true;\n";
    out << "        if (bit_off + w > 64U) {\n";
    out << "            if (base + word_idx + 1U < _cas_rt.wide_words) {\n";
    out << "                uint32_t sh = 64U - bit_off;\n";
    out << "                cur |= (_cas_rt.wide_aval[base + word_idx + 1U] << sh);\n";
    out << "                bcur |= (_cas_rt.wide_bval[base + word_idx + 1U] << sh);\n";
    out << "            } else { ok = false; }\n";
    out << "        }\n";
    out << "        if (ok && (bcur & mask) == 0ULL && (cur & mask) == v) return;\n";
    out << "    }\n";
    out << "    _cas_rt.write_net_slice_u64(eng, nid, lsb, w, v);\n";
    out << "}\n";
    out << "static inline void cas_inline_write_wide_fill(void* eng, uint32_t nid, uint32_t w, uint64_t fill_word) {\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    uint32_t nw = (w + 63U) >> 6U;\n";
    out << "    if (slot != 0xFFFFFFFFU && _cas_rt.wide_aval && _cas_rt.wide_bval && !_cas_rt.nets_bval_mask[nid] && base + nw <= _cas_rt.wide_words) {\n";
    out << "        bool same = true;\n";
    out << "        for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "            uint64_t exp = fill_word;\n";
    out << "            if (k + 1U == nw && (w & 63U) != 0U) exp &= ((1ULL << (w & 63U)) - 1ULL);\n";
    out << "            if (_cas_rt.wide_aval[base + k] != exp || _cas_rt.wide_bval[base + k] != 0ULL) { same = false; break; }\n";
    out << "        }\n";
    out << "        if (same) return;\n";
    out << "    }\n";
    out << "    _cas_rt.write_wide_fill(eng, nid, fill_word);\n";
    out << "}\n";
    out << "static inline void cas_inline_copy_wide_net(void* eng, uint32_t dst_nid, uint32_t src_nid, uint32_t w) {\n";
    out << "    uint32_t dslot = _cas_rt.wide_slot ? _cas_rt.wide_slot[dst_nid] : 0xFFFFFFFFU;\n";
    out << "    uint32_t sslot = _cas_rt.wide_slot ? _cas_rt.wide_slot[src_nid] : 0xFFFFFFFFU;\n";
    out << "    size_t db = (size_t)dslot * 32ULL;\n";
    out << "    size_t sb = (size_t)sslot * 32ULL;\n";
    out << "    uint32_t nw = (w + 63U) >> 6U;\n";
    out << "    if (dslot != 0xFFFFFFFFU && sslot != 0xFFFFFFFFU && _cas_rt.wide_aval && _cas_rt.wide_bval && db + nw <= _cas_rt.wide_words && sb + nw <= _cas_rt.wide_words) {\n";
    out << "        bool same = true;\n";
    out << "        for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "            if (_cas_rt.wide_aval[db + k] != _cas_rt.wide_aval[sb + k] || _cas_rt.wide_bval[db + k] != _cas_rt.wide_bval[sb + k]) { same = false; break; }\n";
    out << "        }\n";
    out << "        if (same) return;\n";
    out << "    }\n";
    out << "    _cas_rt.copy_wide_net(eng, dst_nid, src_nid);\n";
    out << "}\n";
    out << "static inline void cas_inline_write_wide_words(void* eng, uint32_t nid, uint32_t lsb, uint32_t w, const uint64_t* words) {\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    if (slot != 0xFFFFFFFFU && (lsb & 63U) == 0U && _cas_rt.wide_aval && _cas_rt.wide_bval) {\n";
    out << "        size_t base = (size_t)slot * 32ULL + (size_t)(lsb >> 6U);\n";
    out << "        uint32_t nw = (w + 63U) >> 6U;\n";
    out << "        if (base + nw <= _cas_rt.wide_words) {\n";
    out << "            bool same = true;\n";
    out << "            for (uint32_t k = 0; k < nw; ++k) {\n";
    out << "                uint64_t m = (k + 1U == nw && (w & 63U) != 0U) ? ((1ULL << (w & 63U)) - 1ULL) : ~0ULL;\n";
    out << "                if ((_cas_rt.wide_bval[base + k] & m) != 0ULL || (_cas_rt.wide_aval[base + k] & m) != (words[k] & m)) { same = false; break; }\n";
    out << "            }\n";
    out << "            if (same) return;\n";
    out << "        }\n";
    out << "    }\n";
    out << "    _cas_rt.write_wide_words(eng, nid, lsb, w, words);\n";
    out << "}\n";
    out << "static inline void cas_fp_write_u64(uint64_t* __restrict nets, uint32_t nid, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    nets[nid] = val & mask;\n";
    out << "}\n";
    out << "static inline void cas_fp_write_slice_u64(uint64_t* __restrict nets, uint32_t nid, uint32_t lsb, uint32_t w, uint64_t val) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t v = val & mask;\n";
    out << "    nets[nid] = (nets[nid] & ~(mask << lsb)) | (v << lsb);\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_net_4s_a(uint32_t nid, uint32_t w) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    return _cas_rt.nets_u64[nid] & mask;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_net_4s_b(uint32_t nid, uint32_t w) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    return (_cas_rt.nets_bval ? _cas_rt.nets_bval[nid] : 0ULL) & mask;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_wide_slice_4s_a(uint32_t nid, uint32_t lsb, uint32_t w) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    if (slot == 0xFFFFFFFFU || !_cas_rt.wide_aval) return 0ULL;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    uint32_t word_idx = lsb >> 6U;\n";
    out << "    uint32_t bit_off = lsb & 63U;\n";
    out << "    if (base + word_idx >= _cas_rt.wide_words) return 0ULL;\n";
    out << "    uint64_t aval = _cas_rt.wide_aval[base + word_idx] >> bit_off;\n";
    out << "    if (bit_off + w > 64U && base + word_idx + 1U < _cas_rt.wide_words) {\n";
    out << "        aval |= (_cas_rt.wide_aval[base + word_idx + 1U] << (64U - bit_off));\n";
    out << "    }\n";
    out << "    return aval & mask;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_wide_slice_4s_b(uint32_t nid, uint32_t lsb, uint32_t w) {\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint32_t slot = _cas_rt.wide_slot ? _cas_rt.wide_slot[nid] : 0xFFFFFFFFU;\n";
    out << "    if (slot == 0xFFFFFFFFU || !_cas_rt.wide_bval) return mask;\n";
    out << "    size_t base = (size_t)slot * 32ULL;\n";
    out << "    uint32_t word_idx = lsb >> 6U;\n";
    out << "    uint32_t bit_off = lsb & 63U;\n";
    out << "    if (base + word_idx >= _cas_rt.wide_words) return mask;\n";
    out << "    uint64_t bval = _cas_rt.wide_bval[base + word_idx] >> bit_off;\n";
    out << "    if (bit_off + w > 64U && base + word_idx + 1U < _cas_rt.wide_words) {\n";
    out << "        bval |= (_cas_rt.wide_bval[base + word_idx + 1U] << (64U - bit_off));\n";
    out << "    }\n";
    out << "    return bval & mask;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_huge_slice_4s_a(uint32_t nid, uint32_t lsb, uint32_t w) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    return _cas_rt.read_huge_slice_u64(_cas_rt.eng, nid, lsb, w, &b);\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_huge_slice_4s_b(uint32_t nid, uint32_t lsb, uint32_t w) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    _cas_rt.read_huge_slice_u64(_cas_rt.eng, nid, lsb, w, &b);\n";
    out << "    return b;\n";
    out << "}\n";
    out << "static inline uint64_t cas_leaf_4s_a(void* eng, uint32_t ei, uint32_t si) {\n";
    out << "    uint64_t b = 0ULL; uint32_t w = 0U;\n";
    out << "    return _cas_rt.eval_expr_u64(eng, _cas_rt.exprs[ei], _cas_rt.scopes[si], &b, &w);\n";
    out << "}\n";
    out << "static inline uint64_t cas_leaf_4s_b(void* eng, uint32_t ei, uint32_t si) {\n";
    out << "    uint64_t b = 0ULL; uint32_t w = 0U;\n";
    out << "    _cas_rt.eval_expr_u64(eng, _cas_rt.exprs[ei], _cas_rt.scopes[si], &b, &w);\n";
    out << "    return b;\n";
    out << "}\n";
    out << "static inline uint64_t cas_mux4s_a(uint64_t ca, uint64_t cb, uint64_t ta, uint64_t tb, uint64_t fa, uint64_t fb) {\n";
    out << "    if ((ca & ~cb) != 0ULL) return ta;\n";
    out << "    if (cb == 0ULL) return fa;\n";
    out << "    uint64_t diff = (ta ^ fa) | tb | fb;\n";
    out << "    return ta | diff;\n";
    out << "}\n";
    out << "static inline uint64_t cas_mux4s_b(uint64_t ca, uint64_t cb, uint64_t ta, uint64_t tb, uint64_t fa, uint64_t fb) {\n";
    out << "    if ((ca & ~cb) != 0ULL) return tb;\n";
    out << "    if (cb == 0ULL) return fb;\n";
    out << "    return (ta ^ fa) | tb | fb;\n";
    out << "}\n";
    out << "static inline uint64_t cas_lnot4s_a(uint64_t a, uint64_t b) {\n";
    out << "    if ((a & ~b) != 0ULL) return 0ULL;\n";
    out << "    return 1ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_lnot4s_b(uint64_t a, uint64_t b) {\n";
    out << "    if ((a & ~b) != 0ULL) return 0ULL;\n";
    out << "    return (b != 0ULL) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_land4s_a(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((la == 0ULL && lb == 0ULL) || (ra == 0ULL && rb == 0ULL)) return 0ULL;\n";
    out << "    return 1ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_land4s_b(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((la == 0ULL && lb == 0ULL) || (ra == 0ULL && rb == 0ULL)) return 0ULL;\n";
    out << "    if ((la & ~lb) != 0ULL && (ra & ~rb) != 0ULL) return 0ULL;\n";
    out << "    return 1ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_lor4s_a(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((la & ~lb) != 0ULL || (ra & ~rb) != 0ULL) return 1ULL;\n";
    out << "    return (lb != 0ULL || rb != 0ULL) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_lor4s_b(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((la & ~lb) != 0ULL || (ra & ~rb) != 0ULL) return 0ULL;\n";
    out << "    return (lb != 0ULL || rb != 0ULL) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_eq4s_a(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((lb | rb) != 0ULL) return 1ULL;\n";
    out << "    return (la == ra) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_eq4s_b(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    return ((lb | rb) != 0ULL) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline uint64_t cas_neq4s_a(uint64_t la, uint64_t lb, uint64_t ra, uint64_t rb) {\n";
    out << "    if ((lb | rb) != 0ULL) return 1ULL;\n";
    out << "    return (la != ra) ? 1ULL : 0ULL;\n";
    out << "}\n";
    out << "static inline void cas_resolve4s_wire(uint64_t& a1, uint64_t& b1, uint64_t a2, uint64_t b2) {\n";
    out << "    uint64_t z1 = (~a1) & b1, z2 = (~a2) & b2;\n";
    out << "    uint64_t x1 = a1 & b1, x2 = a2 & b2;\n";
    out << "    uint64_t eq = ~(a1 ^ a2) & ~(b1 ^ b2);\n";
    out << "    uint64_t conflict = ~z1 & ~z2 & (x1 | x2 | ~eq);\n";
    out << "    uint64_t oa = (z1 & a2) | (z2 & a1) | (~z1 & ~z2 & ~x1 & ~x2 & eq & a1) | conflict;\n";
    out << "    uint64_t ob = (z1 & b2) | (z2 & b1) | conflict;\n";
    out << "    a1 = oa; b1 = ob;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_mem_word(uint32_t mi, int64_t idx, uint32_t wi, bool& has_xz) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    uint64_t v = _cas_rt.read_mem_word(_cas_rt.mems[mi], idx, wi, &b);\n";
    out << "    if (b != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return v;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_mem_slice(uint32_t mi, int64_t idx, uint32_t lsb, uint32_t w, bool& has_xz) {\n";
    out << "    uint32_t wi = lsb >> 6U, bo = lsb & 63U;\n";
    out << "    uint64_t b0 = 0ULL, a0 = _cas_rt.read_mem_word(_cas_rt.mems[mi], idx, wi, &b0);\n";
    out << "    uint64_t a = a0 >> bo, b = b0 >> bo;\n";
    out << "    if (bo + w > 64U) {\n";
    out << "        uint32_t sh = 64U - bo;\n";
    out << "        uint64_t b1 = 0ULL, a1 = _cas_rt.read_mem_word(_cas_rt.mems[mi], idx, wi + 1U, &b1);\n";
    out << "        a |= (a1 << sh); b |= (b1 << sh);\n";
    out << "    }\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    if ((b & m) != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return a & m;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_mem_u64(uint32_t mi, int64_t idx, bool& has_xz) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    uint64_t a = _cas_rt.read_mem_u64(_cas_rt.eng, _cas_rt.mems[mi], idx, &b);\n";
    out << "    if (b != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return a;\n";
    out << "}\n";
    out << "static inline uint64_t cas_read_mem_slice_u64(uint32_t mi, int64_t idx, uint32_t lsb, uint32_t w, bool& has_xz) {\n";
    out << "    uint32_t wi = lsb >> 6U;\n";
    out << "    uint32_t bo = lsb & 63U;\n";
    out << "    uint64_t mask = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t a = cas_read_mem_word(mi, idx, wi, has_xz) >> bo;\n";
    out << "    if (bo + w > 64U && !has_xz) {\n";
    out << "        a |= (cas_read_mem_word(mi, idx, wi + 1U, has_xz) << (64U - bo));\n";
    out << "    }\n";
    out << "    return a & mask;\n";
    out << "}\n\n";
}

bool AstNativeCodeGen::decompile_ast_rca(
    const ResolvedContinuousAssign& rca,
    size_t id,
    Engine& engine,
    std::vector<void*>& out_exprs,
    std::vector<std::string>& out_scopes,
    std::ostream& out,
    bool* out_topo_eligible,
    std::vector<uint32_t>* out_read_nids,
    std::string* out_topo_body
) {
    if (out_topo_eligible) *out_topo_eligible = false;
    if (out_read_nids) out_read_nids->clear();
    if (out_topo_body) out_topo_body->clear();
    if (rca.drivers.empty() || rca.drivers.size() > 16) return false;
    if (rca.target.net_id >= engine.netlist.size()) return false;
    const auto& tnet = engine.netlist[rca.target.net_id];
    uint32_t tw = rca.target.width;
    if (tw == 0 || tw > 2048 || tnet.type_name == "real" || tnet.type_name == "shortreal" || tnet.type_name == "string") {
        return false;
    }
    if (rca.drivers.size() > 1 &&
        (tnet.kind == NetKind::WAND || tnet.kind == NetKind::WOR ||
         tnet.kind == NetKind::TRI1 || tnet.kind == NetKind::TRI0)) {
        return false;
    }
    for (const auto& drv : rca.drivers) {
        if (drv.is_gate || !drv.rhs) return false;
    }
    bool is_slice = (rca.target.offset != 0 || tw != tnet.width);
    std::vector<void*> dummy_stmts;
    LowerCtx ctx{engine, rca.drivers[0].scope, out_exprs, dummy_stmts, out_scopes};
    if (tnet.width > 2048 || rca.drivers.size() > 1) {
        uint32_t nw = (tw + 63U) / 64U;
        struct DrvWords { std::vector<std::string> a, b; };
        std::vector<DrvWords> drvs;
        drvs.reserve(rca.drivers.size());
        for (const auto& drv : rca.drivers) {
            LowerCtx dctx{engine, drv.scope, out_exprs, dummy_stmts, out_scopes};
            DrvWords dw;
            uint32_t rw = 0;
            if (!lower_wide_expr_4s(drv.rhs, dctx, dw.a, dw.b, rw, tw) || dw.a.empty()) {
                return false;
            }
            drvs.push_back(std::move(dw));
        }
        out << "extern \"C\" void eval_native_ast_rca_" << id << "(void* _eng, void* _rca) {\n";
        out << "    uint64_t _a[" << nw << "] = {\n";
        for (uint32_t k = 0; k < nw; ++k) {
            std::string term = (k < drvs[0].a.size()) ? drvs[0].a[k] : "0ULL";
            uint32_t cw = (k + 1 == nw && (tw & 63U) != 0) ? (tw & 63U) : 64U;
            out << "        ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
        }
        out << "    };\n";
        out << "    uint64_t _b[" << nw << "] = {\n";
        for (uint32_t k = 0; k < nw; ++k) {
            std::string term = (k < drvs[0].b.size()) ? drvs[0].b[k] : "0ULL";
            uint32_t cw = (k + 1 == nw && (tw & 63U) != 0) ? (tw & 63U) : 64U;
            out << "        ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
        }
        out << "    };\n";
        for (size_t di = 1; di < drvs.size(); ++di) {
            for (uint32_t k = 0; k < nw; ++k) {
                std::string ta = (k < drvs[di].a.size()) ? drvs[di].a[k] : "0ULL";
                std::string tb = (k < drvs[di].b.size()) ? drvs[di].b[k] : "0ULL";
                uint32_t cw = (k + 1 == nw && (tw & 63U) != 0) ? (tw & 63U) : 64U;
                out << "    cas_resolve4s_wire(_a[" << k << "], _b[" << k << "], (" << ta << ") & " << mask_str(cw)
                    << ", (" << tb << ") & " << mask_str(cw) << ");\n";
            }
        }
        out << "    _cas_rt.write_huge_slice_4s(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, _a, _b);\n";
        out << "}\n\n";
        return true;
    }
    if (tw > 64) {
        std::vector<std::string> rwords;
        uint32_t rw = 0;
        if (!lower_wide_expr(rca.drivers[0].rhs, ctx, rwords, rw) || rwords.empty()) {
            return false;
        }
        for (const auto& w : rwords) {
            if (w.find("cas_read_mem_") != std::string::npos) return false;
        }
        uint32_t nw = (tw + 63U) / 64U;
        out << "extern \"C\" void eval_native_ast_rca_" << id << "(void* _eng, void* _rca) {\n";
        out << "    bool _has_xz = false;\n";
        out << "    uint64_t _w[" << nw << "] = {\n";
        for (uint32_t k = 0; k < nw; ++k) {
            std::string term = (k < rwords.size()) ? rwords[k] : "0ULL";
            uint32_t cw = (k + 1 == nw && (tw & 63U) != 0) ? (tw & 63U) : 64U;
            out << "        ((" << term << ") & " << mask_str(cw) << ")" << (k + 1 < nw ? "," : "") << "\n";
        }
        out << "    };\n";
        out << "    if (_has_xz) { _cas_rt.eval_rca_ast(_eng, _rca); return; }\n";
        if (tnet.width <= 2048) {
            out << "    cas_inline_write_wide_words(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, _w);\n";
        } else {
            out << "    static const uint64_t _zb[" << nw << "] = {};\n";
            out << "    _cas_rt.write_huge_slice_4s(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, _w, _zb);\n";
        }
        out << "}\n\n";
        return true;
    }
    std::string rcpp;
    uint32_t rw = 0; bool rs = false;
    if (!lower_expr(rca.drivers[0].rhs, ctx, rcpp, rw, rs, tw)) {
        return false;
    }
    if (rcpp.rfind("cas_ast_leaf_u64(", 0) == 0) {
        return false;
    }
    bool topo_ok = (tnet.width <= 64 && tw <= 64 && rca.target.offset + tw <= 64 &&
                    rcpp.find("cas_read_mem_") == std::string::npos &&
                    rcpp.find("cas_ast_leaf_u64(") == std::string::npos &&
                    rcpp.find("_cas_rt.exec_stmt") == std::string::npos &&
                    rcpp.find("cas_read_wide_slice_u64(") == std::string::npos &&
                    rcpp.find("cas_read_huge_slice_u64(") == std::string::npos);
    if (topo_ok) {
        if (out_topo_eligible) *out_topo_eligible = true;
        if (out_read_nids) *out_read_nids = ctx.read_nids;
        if (out_topo_body) {
            size_t t_nid = rca.target.net_id;
            size_t t_cid = engine.get_canonical_net_id(t_nid);
            std::ostringstream tss;
            tss << "    { bool _has_xz = false; uint64_t _v = (" << rcpp << ") & " << mask_str(tw) << "; if (!_has_xz) { ";
            if (tnet.width > 64) {
                tss << "cas_write_wide_slice_u64(_cas_rt.eng, " << t_nid << "U, " << rca.target.offset << "U, " << tw << "U, _v); ";
            } else {
                auto emit_wr = [&](size_t dst) {
                    if (is_slice) {
                        tss << "if (!_cas_rt.nets_bval_mask[" << dst << "U]) { nets[" << dst
                            << "U] = (nets[" << dst << "U] & ~(" << mask_str(tw) << " << " << rca.target.offset
                            << "U)) | (_v << " << rca.target.offset << "U); } ";
                    } else {
                        tss << "nets[" << dst << "U] = _v; ";
                    }
                };
                emit_wr(t_nid);
                if (t_cid != t_nid) emit_wr(t_cid);
                if (t_cid < engine.alias_members.size()) {
                    for (size_t oid : engine.alias_members[t_cid]) {
                        if (oid != t_nid && oid != t_cid) emit_wr(oid);
                    }
                }
            }
            tss << "} }\n";
            *out_topo_body = tss.str();
        }
    }
    out << "extern \"C\" void eval_native_ast_rca_" << id << "(void* _eng, void* _rca) {\n";
    out << "    bool _has_xz = false;\n";
    out << "    uint64_t _v = (" << rcpp << ") & " << mask_str(tw) << ";\n";
    out << "    if (_has_xz) { _cas_rt.eval_rca_ast(_eng, _rca); return; }\n";
    if (is_slice) {
        if (tnet.width <= 64) {
            out << "    cas_inline_write_slice_u64(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, _v);\n";
        } else if (tnet.width <= 2048) {
            out << "    cas_write_wide_slice_u64(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, _v);\n";
        } else {
            out << "    { uint64_t _za = 0ULL; _cas_rt.write_huge_slice_4s(_eng, " << rca.target.net_id << "U, " << rca.target.offset << "U, " << tw << "U, &_v, &_za); }\n";
        }
    } else {
        out << "    cas_inline_write_u64(_eng, " << rca.target.net_id << "U, " << tw << "U, _v);\n";
    }
    out << "}\n\n";
    return true;
}

bool AstNativeCodeGen::decompile_ast_proc(
    const BoundProcess& bp,
    size_t id,
    Engine& engine,
    std::vector<void*>& out_exprs,
    std::vector<void*>& out_stmts,
    std::vector<std::string>& out_scopes,
    std::ostream& out,
    bool* out_fp_eligible,
    std::vector<uint32_t>* out_read_nids,
    std::vector<uint32_t>* out_write_nids,
    bool* out_fp_uses_leaf
) {
    if (out_fp_eligible) *out_fp_eligible = false;
    if (out_read_nids) out_read_nids->clear();
    if (out_write_nids) out_write_nids->clear();
    if (out_fp_uses_leaf) *out_fp_uses_leaf = false;
    if (!bp.proc || bp.proc->body.empty()) return false;
    bool is_seq = (bp.proc->type == ProcessType::SEQUENTIAL);
    if (is_seq) {
        if (bp.is_native_seq || bp.is_native_seq_ext) return false;
        for (const auto& s : bp.proc->body) {
            if (dynamic_cast<DelayStatementNode*>(s.get())) return false;
        }
    }
    LowerCtx ctx{engine, bp.scope, out_exprs, out_stmts, out_scopes};
    ctx.bp = &bp;
    std::ostringstream body_ss;
    for (size_t si = 0; si < bp.proc->body.size(); ++si) {
        const auto& s = bp.proc->body[si];
        if (!lower_stmt(s.get(), ctx, body_ss, 1)) {
            if (std::getenv("CAS_AUDIT_FALLBACK_WHY")) {
                fprintf(stderr, "[FB_PROC] pid=%zu scope=%s stmt=%zu/%zu type=%s\n",
                        id, bp.scope.c_str(), si, bp.proc->body.size(), s ? typeid(*s).name() : "null");
            }
            return false;
        }
    }
    std::string body_str = body_ss.str();
    out << "extern \"C\" void eval_native_ast_proc_" << id << "(void* _eng, void* _bp) {\n";
    out << "  auto _run_body = [&]() -> bool {\n";
    out << body_str;
    out << "    return true;\n";
    out << "  };\n";
    out << "  if (!_run_body()) {\n";
    for (const auto& s : bp.proc->body) {
        uint32_t si = ctx.reg_stmt(s.get());
        out << "    _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
    }
    out << "  }\n";
    out << "}\n\n";

    if (!is_seq && out_fp_eligible && !ctx.has_unlowered_stmt && (!ctx.write_nids.empty() || ctx.has_mem_writes) &&
        body_str.find("_cas_rt.write_net_") == std::string::npos &&
        body_str.find("_cas_rt.write_wide_") == std::string::npos &&
        body_str.find("_cas_rt.write_huge_") == std::string::npos) {
        std::sort(ctx.write_nids.begin(), ctx.write_nids.end());
        ctx.write_nids.erase(std::unique(ctx.write_nids.begin(), ctx.write_nids.end()), ctx.write_nids.end());
        if (ctx.write_nids.size() <= 256) {
            bool has_leaf = (body_str.find("cas_ast_leaf_u64(") != std::string::npos);
            bool w_ok = true;
            for (uint32_t wid : ctx.write_nids) {
                if (wid >= engine.netlist.size() || engine.netlist[wid].width == 0 ||
                    engine.netlist[wid].width > 2048U || engine.netlist[wid].has_procedural_assign) {
                    w_ok = false; break;
                }
                if (!engine.module_path_delays.empty()) {
                    size_t cid = engine.get_canonical_net_id(wid);
                    for (const auto& mpd : engine.module_path_delays) {
                        if (mpd.dst_net_id == cid) { w_ok = false; break; }
                    }
                    if (!w_ok) break;
                }
            }
            if (w_ok) {
                LowerCtx fp_ctx{engine, bp.scope, out_exprs, out_stmts, out_scopes};
                fp_ctx.for_fixpoint = true;
                std::ostringstream fp_ss;
                bool fp_ok = true;
                for (const auto& s : bp.proc->body) {
                    if (!lower_stmt(s.get(), fp_ctx, fp_ss, 1)) {
                        fp_ok = false; break;
                    }
                }
                if (fp_ok && fp_ss.str().find("_cas_rt.exec_stmt") == std::string::npos) {
                    std::sort(fp_ctx.read_nids.begin(), fp_ctx.read_nids.end());
                    fp_ctx.read_nids.erase(std::unique(fp_ctx.read_nids.begin(), fp_ctx.read_nids.end()), fp_ctx.read_nids.end());
                    out << "extern \"C\" bool eval_fp_ast_proc_" << id << "(uint64_t* __restrict nets) {\n";
                    out << "  void* _eng = _cas_rt.eng;\n  (void)_eng;\n";
                    out << fp_ss.str();
                    out << "  return true;\n";
                    out << "}\n\n";
                    if (out_fp_eligible) *out_fp_eligible = true;
                    if (out_read_nids) *out_read_nids = std::move(fp_ctx.read_nids);
                    if (out_write_nids) *out_write_nids = std::move(ctx.write_nids);
                    if (out_fp_uses_leaf) *out_fp_uses_leaf = (fp_ss.str().find("cas_ast_leaf_u64(") != std::string::npos);
                }
            }
        }
    }
    return true;
}
