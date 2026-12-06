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
};

struct AstNativeCodeGen::LowerCtx {
    Engine& engine;
    std::string scope;
    std::vector<void*>& out_exprs;
    std::vector<void*>& out_stmts;
    std::vector<std::string>& out_scopes;
    std::unordered_map<std::string, AstLocalVar> locals;
    std::vector<uint32_t> read_nids;
    std::vector<uint32_t> write_nids;
    bool for_fixpoint = false;
    bool has_unlowered_stmt = false;
    bool has_mem_writes = false;
    uint32_t next_loc_id = 0;

    uint32_t reg_expr(ExpressionNode* e) {
        uint32_t idx = static_cast<uint32_t>(out_exprs.size());
        out_exprs.push_back(static_cast<void*>(e));
        return idx;
    }
    uint32_t reg_stmt(StatementNode* s) {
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
        if (ctx && ctx->locals.count(id->name)) return false;
        uint64_t v = 0; uint32_t w = 0; bool s = false;
        if (lookup_const_u64(engine, scope, id->name, v, w, s)) {
            if (s && w > 0 && w < 64 && ((v >> (w - 1)) & 1ULL)) v |= (~0ULL << w);
            out = static_cast<int64_t>(v);
            return true;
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
    uint32_t& out_off, uint32_t& out_w, bool& out_s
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
    bool allow_member_arr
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
    if (!resolve_nested_member(engine, scope, st, member_path, m_off, m_w, m_s)) return false;

    uint32_t base_off = 0;
    if (has_idx) {
        const StructMember* sm_arr = (allow_member_arr && st->total_width == net_width && member_path.find('.') == std::string::npos)
                                       ? st->get_member(member_path)
                                       : nullptr;
        if (sm_arr && sm_arr->elem_width > 1 && sm_arr->width > sm_arr->elem_width && sm_arr->width % sm_arr->elem_width == 0) {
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
            if (msb_v < 0 || msb_v >= m_w) return false;
            m_off += static_cast<uint32_t>(msb_v);
            m_w = 1;
            m_s = false;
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
        }
    }
    out_off = m_off;
    out_w = m_w;
    out_s = m_s;
    return true;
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
        if (!ctx.locals.empty()) return false;
        if (ctx.locals.empty()) {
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
        if (ctx.locals.empty()) {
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
        if (!ma->index_expr && !ma->has_member_select) {
            size_t flat_nid = ctx.engine.get_net_id(ctx.scope, ma->var_name + "." + ma->member_name);
            if (flat_nid != (size_t)-1 && flat_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(flat_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 0 && net.width <= 64 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                    out_w = net.width;
                    out_s = net.is_signed;
                    out_cpp = "(_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : (_cas_rt.nets_u64[" + std::to_string(nid) + "U] & " + mask_str(net.width) + "))";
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
            if (net.width > 0 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                uint32_t m_off = 0, m_w = 0; bool m_s = false;
                if (resolve_member_on_net(ctx.engine, ctx.scope, ma->var_name, net.type_name, net.width,
                                              ma->member_name, ma->index_expr.get(), ma->has_member_select,
                                              ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                              ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                              m_off, m_w, m_s, &ctx) && m_w > 0 && m_w <= 64) {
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
                // Dynamic array-of-struct indexing: arr[idx].field
                if (ma->index_expr && !ma->has_member_select) {
                    std::string fp = ma->member_name;
                    auto dp = fp.find('.');
                    if (dp != std::string::npos) fp = fp.substr(0, dp);
                    std::string tname = net.type_name;
                    if (tname.empty()) {
                        std::string full_n = ctx.scope.empty() ? ma->var_name : (ctx.scope + "." + ma->var_name);
                        auto it_vt = ctx.engine.var_to_struct_type.find(full_n);
                        if (it_vt != ctx.engine.var_to_struct_type.end()) tname = it_vt->second;
                    }
                    const PackedStructType* st = !tname.empty() ? find_struct(ctx.engine, ctx.scope, tname) : nullptr;
                    if (!st && !tname.empty()) {
                        for (const auto& kv : ctx.engine.struct_types) {
                            if (kv.second.total_width > 0 && net.width % kv.second.total_width == 0 &&
                                kv.second.get_member(fp) && kv.first.find(tname) != std::string::npos) {
                                st = &kv.second; break;
                            }
                        }
                    }
                    uint32_t fm_off = 0, fm_w = 0; bool fm_s = false;
                    if (st && st->total_width > 0 && net.width % st->total_width == 0 &&
                        resolve_nested_member(ctx.engine, ctx.scope, st, ma->member_name, fm_off, fm_w, fm_s) &&
                        fm_w > 0 && fm_w <= 64) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(ma->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                            const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, ma->var_name);
                            int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                            bool is_asc = (vdm && !vdm->dimensions.empty() && vdm->dimensions[0].left < vdm->dimensions[0].right);
                            if (!is_asc) {
                                uint32_t elem_w = st->total_width;
                                out_w = fm_w; out_s = fm_s;
                                if (net.width <= 64) {
                                    out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL + " + std::to_string(fm_off) + "LL); return (_i >= 0 && _b + " + std::to_string(fm_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? (_cas_rt.nets_bval_mask[" + std::to_string(nid) + "U] ? (_has_xz = true, 0ULL) : ((_cas_rt.nets_u64[" + std::to_string(nid) + "U] >> (uint32_t)_b) & " + mask_str(fm_w) + ")) : 0ULL; }())";
                                } else {
                                    const char* fn = (net.width > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                    out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL + " + std::to_string(fm_off) + "LL); return (_i >= 0 && _b + " + std::to_string(fm_w) + "ULL <= " + std::to_string(net.width) + "ULL) ? " + std::string(fn) + std::to_string(nid) + "U, (uint32_t)_b, " + std::to_string(fm_w) + "U, _has_xz) : 0ULL; }())";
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
        if (idx->extra_indices.empty() && !idx->has_bit_select) {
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
                }
            }
            if (base_ok) {
                ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : idx->index_expr.get();
                ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                uint32_t slsb = 0, sw = 0;
                if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                        vdm, container_w, ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0 && sw <= 64) {
                    out_w = sw;
                    out_s = false;
                    if (wide_nid != (size_t)-1) {
                        const char* fn = (container_w > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                        out_cpp = std::string(fn) + std::to_string(wide_nid) + "U, " + std::to_string(slsb) + "U, " + std::to_string(sw) + "U, _has_xz)";
                    } else {
                        out_cpp = "((" + base_cpp + " >> " + std::to_string(slsb) + "U) & " + mask_str(sw) + ")";
                    }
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
                    }
                    if (dim_ok && elem_w > 0 && elem_w <= 64) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        if (lower_expr(idx->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                            int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                            out_w = static_cast<uint32_t>(elem_w); out_s = false;
                            if (wide_nid != (size_t)-1) {
                                const char* fn = (container_w > 2048) ? "cas_read_huge_slice_u64(" : "cas_read_wide_slice_u64(";
                                out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL); return (_i >= 0 && _b + " + std::to_string(elem_w) + "ULL <= " + std::to_string(container_w) + "ULL) ? " + std::string(fn) + std::to_string(wide_nid) + "U, (uint32_t)_b, " + std::to_string(elem_w) + "U, _has_xz) : 0ULL; }())";
                            } else {
                                out_cpp = "([&]() -> uint64_t { int64_t _i = (int64_t)(" + icpp + ") - (" + std::to_string(low) + "LL); uint64_t _b = (uint64_t)(_i * " + std::to_string(elem_w) + "LL); return (_i >= 0 && _b + " + std::to_string(elem_w) + "ULL <= " + std::to_string(container_w) + "ULL) ? (((" + base_cpp + ") >> (uint32_t)_b) & " + mask_str(static_cast<uint32_t>(elem_w)) + ") : 0ULL; }())";
                            }
                            return true;
                        }
                    }
                }
                if (idx->is_part_select && (idx->is_plus_colon || idx->is_minus_colon) && idx->msb_expr && idx->lsb_expr &&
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
        } else if (!idx->is_part_select && idx->extra_indices.empty() && !idx->has_bit_select && idx->index_expr && !ctx.locals.count(idx->name)) {
            std::string scoped_mem;
            if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, idx->name, scoped_mem)) {
                if (!mptr->is_real && mptr->word_width > 0 && mptr->word_width <= 64) {
                    std::string icpp; uint32_t iw = 0; bool is = false;
                    if (lower_expr(idx->index_expr.get(), ctx, icpp, iw, is, 32) && iw > 0) {
                        uint32_t mi = ctx.reg_mem(mptr, scoped_mem);
                        std::string idx_i64 = (is && iw < 64)
                            ? ("(int64_t)cas_sign_extend64((uint64_t)(" + icpp + "), " + std::to_string(iw) + "U, 64U)")
                            : (is ? ("(int64_t)(" + icpp + ")") : ("(int64_t)(uint64_t)((" + icpp + ") & " + mask_str(iw) + ")"));
                        out_w = mptr->word_width;
                        out_s = false;
                        out_cpp = "(cas_read_mem_u64(" + std::to_string(mi) + "U, " + idx_i64 + ", _has_xz) & " + mask_str(mptr->word_width) + ")";
                        return true;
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

    // Leaf AST fallback for any complex sub-expression (CVA6Cfg.*, FunctionCallNode, StaticCast, etc.)
    if (!ctx.locals.empty()) return false;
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
        if (idx->extra_indices.empty() && !idx->has_bit_select && !ctx.locals.count(idx->name)) {
            size_t raw_nid = (idx->is_bound && idx->cached_net_id != UINT32_MAX)
                                 ? static_cast<size_t>(idx->cached_net_id)
                                 : ctx.engine.get_net_id(ctx.scope, idx->name);
            if (raw_nid != (size_t)-1 && raw_nid < ctx.engine.netlist.size()) {
                size_t nid = ctx.engine.get_canonical_net_id(raw_nid);
                const auto& net = ctx.engine.netlist[nid];
                if (net.width > 64 && net.width <= 2048 && net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    const VariableDimMetadata* vdm = find_vdm(ctx.engine, ctx.scope, idx->name);
                    ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : idx->index_expr.get();
                    ExpressionNode* lsb_e = idx->is_part_select ? idx->lsb_expr.get() : nullptr;
                    uint32_t slsb = 0, sw = 0;
                    if (resolve_const_slice(msb_e, lsb_e, idx->is_part_select, idx->is_plus_colon, idx->is_minus_colon,
                                            vdm, net.width, ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 64 && sw <= 2048) {
                        ctx.read_nids.push_back(static_cast<uint32_t>(nid));
                        size_t nw = (sw + 63U) / 64U;
                        for (size_t k = 0; k < nw; ++k) {
                            uint32_t cw = (k + 1 == nw && (sw & 63U) != 0) ? (sw & 63U) : 64U;
                            out_words.push_back("cas_read_wide_slice_u64(" + std::to_string(nid) + "U, " + std::to_string(slsb + k * 64U) + "U, " + std::to_string(cw) + "U, _has_xz)");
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
                if (resolve_member_on_net(ctx.engine, ctx.scope, eff_var, net.type_name, net.width,
                                          eff_mem, ma->index_expr.get(), ma->has_member_select,
                                          ma->member_msb_expr.get(), ma->member_lsb_expr.get(),
                                          ma->is_part_select, ma->is_plus_colon, ma->is_minus_colon,
                                          m_off, m_w, m_s, &ctx, true) && m_w > 0 && m_w <= 2048) {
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
    }

    if (auto idx = dynamic_cast<IndexSelectNode*>(node)) {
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
                    ExpressionNode* msb_e = idx->is_part_select ? idx->msb_expr.get() : idx->index_expr.get();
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

    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        for (const auto& s : blk->statements) {
            if (!lower_stmt(s.get(), ctx, out, indent)) return false;
        }
        return true;
    }

    if (auto vd = dynamic_cast<VarDeclStatementNode*>(stmt)) {
        if (vd->is_queue || vd->is_dynamic_array || vd->is_associative_array ||
            vd->is_class_handle || vd->is_covergroup_handle || vd->is_chandle ||
            vd->is_semaphore || vd->is_mailbox || vd->is_virtual_interface ||
            vd->is_unpacked_array || vd->is_static || vd->width == 0 || vd->width > 64 ||
            vd->type_name == "real" || vd->type_name == "shortreal" || vd->type_name == "string") {
            return false;
        }
        std::string cname = "_loc_" + std::to_string(ctx.next_loc_id++);
        ctx.locals[vd->var_name] = {cname, vd->width, vd->is_signed};
        if (vd->init_expr) {
            std::string icpp; uint32_t iw = 0; bool is = false;
            if (!lower_expr(vd->init_expr.get(), ctx, icpp, iw, is, vd->width)) return false;
            out << pad << "uint64_t " << cname << " = 0ULL;\n";
            out << pad << "{\n";
            out << pad << "  bool _has_xz = false;\n";
            out << pad << "  " << cname << " = (" << icpp << ") & " << mask_str(vd->width) << ";\n";
            out << pad << "  if (_has_xz) return false;\n";
            out << pad << "}\n";
        } else {
            out << pad << "uint64_t " << cname << " = 0ULL;\n";
        }
        return true;
    }

    if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            !ba->bit_idx && !ba->bit_lsb && !ba->bit_idx2 && !ba->bit_lsb2 &&
            ba->extra_indices.empty() && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            const std::string& lhs = ba->lhs_targets[0];
            auto lit = ctx.locals.find(lhs);
            if (lit != ctx.locals.end()) {
                std::string rcpp; uint32_t rw = 0; bool rs = false;
                if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, lit->second.width)) return false;
                out << pad << "{\n";
                out << pad << "  bool _has_xz = false;\n";
                out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(lit->second.width) << ";\n";
                out << pad << "  if (_has_xz) return false;\n";
                out << pad << "  " << lit->second.cname << " = _v;\n";
                out << pad << "}\n";
                return true;
            }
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
                    ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(net.width) << ";\n";
                    if (ctx.for_fixpoint) {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  cas_fp_write_u64(nets, " << nid << "U, " << net.width << "U, _v);\n";
                    } else if (ctx.locals.empty()) {
                        uint32_t si = ctx.reg_stmt(stmt);
                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                        out << pad << "  else cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                    } else {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  cas_inline_write_u64(_eng, " << nid << "U, " << net.width << "U, _v);\n";
                    }
                    out << pad << "}\n";
                    return true;
                }
                if (!net.has_procedural_assign && net.width > 64 && net.width <= 2048 &&
                    net.type_name != "real" && net.type_name != "shortreal" && net.type_name != "string") {
                    if (auto num = dynamic_cast<NumberNode*>(ba->rhs.get())) {
                        if (num->is_unbased && (num->unbased_char == '0' || num->unbased_char == '1')) {
                            std::string fw = (num->unbased_char == '1') ? "~0ULL" : "0ULL";
                            ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                            out << pad << "cas_inline_write_wide_fill(_eng, " << nid << "U, " << net.width << "U, " << fw << ");\n";
                            return true;
                        }
                    }
                    if (auto sid = dynamic_cast<IdentifierNode*>(ba->rhs.get())) {
                        if (!ctx.locals.count(sid->name)) {
                            size_t s_raw = (sid->is_bound && sid->cached_net_id != UINT32_MAX)
                                               ? static_cast<size_t>(sid->cached_net_id)
                                               : ctx.engine.get_net_id(ctx.scope, sid->name);
                            if (s_raw != (size_t)-1 && s_raw < ctx.engine.netlist.size()) {
                                size_t snid = ctx.engine.get_canonical_net_id(s_raw);
                                const auto& snet = ctx.engine.netlist[snid];
                                if (snet.width == net.width && snet.type_name != "real" && snet.type_name != "shortreal" && snet.type_name != "string") {
                                    ctx.write_nids.push_back(static_cast<uint32_t>(nid));
                                    out << pad << "cas_inline_copy_wide_net(_eng, " << nid << "U, " << snid << "U, " << net.width << "U);\n";
                                    return true;
                                }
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
                                } else if (ctx.locals.empty()) {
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
                                                             false, false, false, m_off, m_w, m_s, &ctx) && m_w > 64 && m_w <= 2048) {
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
                                    if (ctx.locals.empty() && !ctx.for_fixpoint) {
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
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            (ba->bit_idx || ba->bit_lsb) && !ba->bit_idx2 && !ba->bit_lsb2 &&
            ba->extra_indices.empty() && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            const std::string& lhs = ba->lhs_targets[0];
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
                    if (resolve_const_slice(ba->bit_idx.get(), ba->bit_lsb.get(), ba->bit_lsb != nullptr,
                                                ba->is_plus_colon, ba->is_minus_colon, vdm, net.width,
                                                ctx.engine, ctx.scope, slsb, sw, &ctx) && sw > 0 && sw <= 64) {
                        std::string rcpp; uint32_t rw = 0; bool rs = false;
                        if (!lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, sw)) return false;
                        out << pad << "{\n";
                        out << pad << "  bool _has_xz = false;\n";
                        out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(sw) << ";\n";
                        if (ctx.locals.empty() && !ctx.for_fixpoint) {
                            uint32_t si = ctx.reg_stmt(stmt);
                            out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                            out << pad << "  else _cas_rt.write_net_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                        } else {
                            out << pad << "  if (_has_xz) return false;\n";
                            out << pad << "  _cas_rt.write_net_slice_u64(_eng, " << nid << "U, " << slsb << "U, " << sw << "U, _v);\n";
                        }
                        out << pad << "}\n";
                        return true;
                    }
                    if (!ba->bit_lsb && ba->bit_idx && (!vdm || (vdm->dimensions.size() <= 1 && (vdm->dimensions.empty() || vdm->dimensions[0].left >= vdm->dimensions[0].right)))) {
                        std::string icpp; uint32_t iw = 0; bool is = false;
                        std::string rcpp; uint32_t rw = 0; bool rs = false;
                        if (lower_expr(ba->bit_idx.get(), ctx, icpp, iw, is, 32) && iw > 0 &&
                            lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, 1)) {
                            int64_t low = (vdm && !vdm->dimensions.empty()) ? vdm->dimensions[0].low() : 0;
                            out << pad << "{\n";
                            out << pad << "  bool _has_xz = false;\n";
                            out << pad << "  int64_t _idx = (int64_t)(" << icpp << ") - (" << std::to_string(low) << "LL);\n";
                            out << pad << "  uint64_t _v = (" << rcpp << ") & 1ULL;\n";
                            if (ctx.locals.empty() && !ctx.for_fixpoint) {
                                uint32_t si = ctx.reg_stmt(stmt);
                                out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                                out << pad << "  else if (_idx >= 0 && _idx < " << net.width << ") _cas_rt.write_net_slice_u64(_eng, " << nid << "U, (uint32_t)_idx, 1U, _v);\n";
                            } else {
                                out << pad << "  if (_has_xz) return false;\n";
                                out << pad << "  if (_idx >= 0 && _idx < " << net.width << ") _cas_rt.write_net_slice_u64(_eng, " << nid << "U, (uint32_t)_idx, 1U, _v);\n";
                            }
                            out << pad << "}\n";
                            return true;
                        }
                    }
                }
            }
        }
        if (ba->op == "=" && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.size() == 1 && !ba->stream_lhs && ba->intra_delay == 0 && !ba->has_intra_event) {
            if (auto ma = dynamic_cast<MemberAccessNode*>(ba->lhs_target_exprs[0].get())) {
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
                            } else if (ctx.locals.empty()) {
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
            }
        }
        if ((ba->op == "+=" || ba->op == "-=") && ba->lhs_targets.size() == 1 && ba->lhs_target_exprs.empty() &&
            !ba->bit_idx && !ba->bit_lsb && ba->extra_indices.empty() && ba->intra_delay == 0 && !ba->has_intra_event) {
            auto lit = ctx.locals.find(ba->lhs_targets[0]);
            if (lit != ctx.locals.end()) {
                std::string rcpp; uint32_t rw = 0; bool rs = false;
                if (lower_expr(ba->rhs.get(), ctx, rcpp, rw, rs, lit->second.width)) {
                    std::string cop = (ba->op == "+=") ? "+" : "-";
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
        if (!ctx.locals.empty() || ctx.for_fixpoint) return false;
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto ifs = dynamic_cast<IfStatementNode*>(stmt)) {
        std::string ccpp; uint32_t cw = 0; bool cs = false;
        if (!lower_expr(ifs->condition.get(), ctx, ccpp, cw, cs, 1)) return false;
        std::ostringstream then_ss, else_ss;
        for (const auto& s : ifs->then_branch) {
            if (!lower_stmt(s.get(), ctx, then_ss, indent + 1)) return false;
        }
        for (const auto& s : ifs->else_branch) {
            if (!lower_stmt(s.get(), ctx, else_ss, indent + 1)) return false;
        }
        out << pad << "{\n";
        out << pad << "  bool _has_xz = false;\n";
        out << pad << "  uint64_t _cond = (" << ccpp << ");\n";
        if (ctx.locals.empty() && !ctx.for_fixpoint) {
            uint32_t si = ctx.reg_stmt(stmt);
            out << pad << "  if (_has_xz) {\n";
            out << pad << "    _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
            out << pad << "  } else if (_cond != 0ULL) {\n";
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
        return true;
    }

    if (auto cs = dynamic_cast<CaseStatementNode*>(stmt)) {
        if (cs->case_type == CaseType::CASE) {
            std::string scpp; uint32_t sw = 0; bool ss = false;
            if (lower_expr(cs->selector.get(), ctx, scpp, sw, ss, 0) && sw > 0 && sw <= 64) {
                std::ostringstream body_ss;
                bool ok = true;
                bool first = true;
                for (const auto& item : cs->items) {
                    if (item.is_default) continue;
                    std::vector<std::string> m_exprs;
                    if (item.match_expr) {
                        std::string mc; uint32_t mw = 0; bool ms = false;
                        if (!lower_expr(item.match_expr.get(), ctx, mc, mw, ms, sw) || mw == 0) { ok = false; break; }
                        m_exprs.push_back(mc);
                    }
                    for (const auto& me : item.match_exprs) {
                        std::string mc; uint32_t mw = 0; bool ms = false;
                        if (!lower_expr(me.get(), ctx, mc, mw, ms, sw) || mw == 0) { ok = false; break; }
                        m_exprs.push_back(mc);
                    }
                    if (!ok || m_exprs.empty()) { ok = false; break; }
                    body_ss << pad << (first ? "  if (" : "  } else if (");
                    first = false;
                    for (size_t mi = 0; mi < m_exprs.size(); ++mi) {
                        if (mi > 0) body_ss << " || ";
                        body_ss << "((_sel & " << mask_str(sw) << ") == ((" << m_exprs[mi] << ") & " << mask_str(sw) << "))";
                    }
                    body_ss << ") {\n";
                    for (const auto& st : item.statements) {
                        if (!lower_stmt(st.get(), ctx, body_ss, indent + 2)) { ok = false; break; }
                    }
                    if (!ok) break;
                }
                if (ok) {
                    for (const auto& item : cs->items) {
                        if (!item.is_default) continue;
                        body_ss << pad << (first ? "  if (true) {\n" : "  } else {\n");
                        first = false;
                        for (const auto& st : item.statements) {
                            if (!lower_stmt(st.get(), ctx, body_ss, indent + 2)) { ok = false; break; }
                        }
                        break;
                    }
                }
                if (ok && !first) {
                    body_ss << pad << "  }\n";
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _sel = (" << scpp << ");\n";
                    if (ctx.locals.empty() && !ctx.for_fixpoint) {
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
                    return true;
                }
            }
        }
        if (!ctx.locals.empty() || ctx.for_fixpoint) return false;
        ctx.has_unlowered_stmt = true;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (auto fs = dynamic_cast<ForStatementNode*>(stmt)) {
        if (fs->condition && fs->step_stmt) {
            auto saved_locals = ctx.locals;
            std::ostringstream init_ss, step_ss, body_ss;
            bool ok = true;
            if (fs->init_stmt && !lower_stmt(fs->init_stmt.get(), ctx, init_ss, indent + 1)) ok = false;
            std::string ccpp; uint32_t cw = 0; bool cs = false;
            if (ok && !lower_expr(fs->condition.get(), ctx, ccpp, cw, cs, 0)) ok = false;
            if (ok && !lower_stmt(fs->step_stmt.get(), ctx, step_ss, indent + 2)) ok = false;
            if (ok) {
                for (const auto& s : fs->body) {
                    if (!lower_stmt(s.get(), ctx, body_ss, indent + 2)) { ok = false; break; }
                }
            }
            ctx.locals = std::move(saved_locals);
            if (ok) {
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
        if (!ctx.locals.empty() || ctx.for_fixpoint) return false;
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
                if (ctx.locals.empty() && !ctx.for_fixpoint) {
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
        if (!ma->is_non_blocking && !ma->has_member_select &&
            ma->intra_delay == 0 && !ma->has_intra_event && ma->addr_expr && ma->rhs) {
            std::string scoped_mem;
            if (MemoryArray* mptr = resolve_memory_ptr(ctx.engine, ctx.scope, ma->mem_name, scoped_mem)) {
                uint32_t m_off = 0, m_w = mptr->word_width; bool m_s = false;
                bool ok_target = false;
                if (ma->member_name.empty()) {
                    ok_target = (!mptr->is_real && m_w > 0 && m_w <= 64);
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
                        !mptr->is_real && m_w > 0 && m_w <= 64) {
                        ok_target = true;
                    }
                }
                if (ok_target) {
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
                            if (ma->member_name.empty()) {
                                out << pfx << "_cas_rt.write_mem_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, _v);\n";
                            } else {
                                out << pfx << "_cas_rt.write_mem_slice_u64(_cas_rt.eng, _cas_rt.mems[" << mi << "U], _cas_rt.mem_names[" << mi << "U], _idx, " << m_off << "U, " << m_w << "U, _v);\n";
                            }
                        };
                        if (ctx.locals.empty() && !ctx.for_fixpoint) {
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
            }
        }
    }

    if (!ctx.locals.empty() || ctx.for_fixpoint) return false;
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
    out << "    void* const* mems;\n";
    out << "    const char* const* mem_names;\n";
    out << "    uint64_t (*read_mem_u64)(void*, void*, int64_t, uint64_t*);\n";
    out << "    void (*write_mem_u64)(void*, void*, const char*, int64_t, uint64_t);\n";
    out << "    void (*write_mem_slice_u64)(void*, void*, const char*, int64_t, uint32_t, uint32_t, uint64_t);\n";
    out << "    void (*copy_mem)(void*, void*, const char*, void*);\n";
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
    out << "static inline uint64_t cas_read_mem_u64(uint32_t mi, int64_t idx, bool& has_xz) {\n";
    out << "    uint64_t b = 0ULL;\n";
    out << "    uint64_t a = _cas_rt.read_mem_u64(_cas_rt.eng, _cas_rt.mems[mi], idx, &b);\n";
    out << "    if (b != 0ULL) { has_xz = true; return 0ULL; }\n";
    out << "    return a;\n";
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
    std::vector<uint32_t>* out_write_nids
) {
    if (out_fp_eligible) *out_fp_eligible = false;
    if (out_read_nids) out_read_nids->clear();
    if (out_write_nids) out_write_nids->clear();
    if (!bp.proc || bp.proc->body.empty() || bp.proc->type == ProcessType::SEQUENTIAL) return false;
    LowerCtx ctx{engine, bp.scope, out_exprs, out_stmts, out_scopes};
    std::ostringstream body_ss;
    for (const auto& s : bp.proc->body) {
        if (!lower_stmt(s.get(), ctx, body_ss, 1)) {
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

    if (out_fp_eligible && !ctx.has_unlowered_stmt && (!ctx.write_nids.empty() || ctx.has_mem_writes) &&
        body_str.find("cas_ast_leaf_u64(") == std::string::npos &&
        body_str.find("_cas_rt.write_net_") == std::string::npos &&
        body_str.find("_cas_rt.write_wide_") == std::string::npos &&
        body_str.find("_cas_rt.write_huge_") == std::string::npos) {
        std::sort(ctx.write_nids.begin(), ctx.write_nids.end());
        ctx.write_nids.erase(std::unique(ctx.write_nids.begin(), ctx.write_nids.end()), ctx.write_nids.end());
        if (ctx.write_nids.size() <= 256) {
            bool w_ok = true;
            for (uint32_t wid : ctx.write_nids) {
                if (wid >= engine.netlist.size() || engine.netlist[wid].width == 0 ||
                    engine.netlist[wid].width > 2048 || engine.netlist[wid].has_procedural_assign) {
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
                }
            }
        }
    }
    return true;
}
