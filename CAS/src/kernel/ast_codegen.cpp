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
};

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
        }
    }

    if (auto tern = dynamic_cast<TernaryOpNode*>(node)) {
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

    // Leaf AST fallback for any complex sub-expression (CVA6Cfg.*, FunctionCallNode, StaticCast, etc.)
    if (!ctx.locals.empty()) return false;
    uint32_t ei = ctx.reg_expr(node);
    uint32_t si = ctx.reg_scope(ctx.scope);
    out_w = 0;
    out_s = false;
    out_cpp = "cas_ast_leaf_u64(_eng, " + std::to_string(ei) + "U, " + std::to_string(si) + "U, _has_xz)";
    return true;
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
                    out << pad << "{\n";
                    out << pad << "  bool _has_xz = false;\n";
                    out << pad << "  uint64_t _v = (" << rcpp << ") & " << mask_str(net.width) << ";\n";
                    if (ctx.locals.empty()) {
                        uint32_t si = ctx.reg_stmt(stmt);
                        out << pad << "  if (_has_xz) _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
                        out << pad << "  else _cas_rt.write_net_u64(_eng, " << nid << "U, _v);\n";
                    } else {
                        out << pad << "  if (_has_xz) return false;\n";
                        out << pad << "  _cas_rt.write_net_u64(_eng, " << nid << "U, _v);\n";
                    }
                    out << pad << "}\n";
                    return true;
                }
            }
        }
        if (!ctx.locals.empty()) return false;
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
        if (ctx.locals.empty()) {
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
                    if (ctx.locals.empty()) {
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
        if (!ctx.locals.empty()) return false;
        uint32_t si = ctx.reg_stmt(stmt);
        out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
        return true;
    }

    if (!ctx.locals.empty()) return false;
    uint32_t si = ctx.reg_stmt(stmt);
    out << pad << "_cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
    return true;
}

void AstNativeCodeGen::emit_ast_runtime_header(std::ostream& out) {
    out << "typedef void (*NativeAstEvalFn)(void*, void*);\n";
    out << "struct CasAstRuntime {\n";
    out << "    uint64_t* nets_u64;\n";
    out << "    const uint8_t* nets_bval_mask;\n";
    out << "    void* const* exprs;\n";
    out << "    void* const* stmts;\n";
    out << "    const char* const* scopes;\n";
    out << "    uint64_t (*eval_expr_u64)(void*, void*, const char*, uint64_t*, uint32_t*);\n";
    out << "    void (*write_net_u64)(void*, uint32_t, uint64_t);\n";
    out << "    void (*exec_stmt)(void*, void*, void*);\n";
    out << "    void (*eval_rca_ast)(void*, void*);\n";
    out << "};\n";
    out << "extern CasAstRuntime _cas_rt;\n";
    out << "static inline uint64_t cas_ast_leaf_u64(void* eng, uint32_t ei, uint32_t si, bool& has_xz) {\n";
    out << "    uint64_t b = 0; uint32_t w = 0;\n";
    out << "    uint64_t v = _cas_rt.eval_expr_u64(eng, _cas_rt.exprs[ei], _cas_rt.scopes[si], &b, &w);\n";
    out << "    if (b != 0ULL || w > 64U) { has_xz = true; return 0ULL; }\n";
    out << "    return v;\n";
    out << "}\n\n";
}

bool AstNativeCodeGen::decompile_ast_rca(
    const ResolvedContinuousAssign& rca,
    size_t id,
    Engine& engine,
    std::vector<void*>& out_exprs,
    std::vector<std::string>& out_scopes,
    std::ostream& out
) {
    if (rca.drivers.size() != 1 || rca.drivers[0].is_gate || !rca.drivers[0].rhs) return false;
    if (rca.target.net_id >= engine.netlist.size()) return false;
    const auto& tnet = engine.netlist[rca.target.net_id];
    if (rca.target.offset != 0 || rca.target.width != tnet.width) return false;
    if (tnet.width == 0 || tnet.width > 64 || tnet.type_name == "real" || tnet.type_name == "shortreal" || tnet.type_name == "string") {
        return false;
    }
    std::vector<void*> dummy_stmts;
    LowerCtx ctx{engine, rca.drivers[0].scope, out_exprs, dummy_stmts, out_scopes};
    std::string rcpp;
    uint32_t rw = 0; bool rs = false;
    if (!lower_expr(rca.drivers[0].rhs, ctx, rcpp, rw, rs, tnet.width)) {
        return false;
    }
    if (rcpp.rfind("cas_ast_leaf_u64(", 0) == 0) {
        return false;
    }
    out << "extern \"C\" void eval_native_ast_rca_" << id << "(void* _eng, void* _rca) {\n";
    out << "    bool _has_xz = false;\n";
    out << "    uint64_t _v = (" << rcpp << ") & " << mask_str(tnet.width) << ";\n";
    out << "    if (_has_xz) { _cas_rt.eval_rca_ast(_eng, _rca); return; }\n";
    out << "    _cas_rt.write_net_u64(_eng, " << rca.target.net_id << "U, _v);\n";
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
    std::ostream& out
) {
    if (!bp.proc || bp.proc->body.empty() || bp.proc->type == ProcessType::SEQUENTIAL) return false;
    LowerCtx ctx{engine, bp.scope, out_exprs, out_stmts, out_scopes};
    std::ostringstream body_ss;
    for (const auto& s : bp.proc->body) {
        if (!lower_stmt(s.get(), ctx, body_ss, 1)) {
            return false;
        }
    }
    out << "extern \"C\" void eval_native_ast_proc_" << id << "(void* _eng, void* _bp) {\n";
    out << "  auto _run_body = [&]() -> bool {\n";
    out << body_ss.str();
    out << "    return true;\n";
    out << "  };\n";
    out << "  if (!_run_body()) {\n";
    for (const auto& s : bp.proc->body) {
        uint32_t si = ctx.reg_stmt(s.get());
        out << "    _cas_rt.exec_stmt(_eng, _cas_rt.stmts[" << si << "U], _bp);\n";
    }
    out << "  }\n";
    out << "}\n\n";
    return true;
}
