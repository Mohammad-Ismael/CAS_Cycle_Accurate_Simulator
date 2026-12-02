#include "elaborator_internal.hpp"

static std::unique_ptr<ExpressionNode> substitute_genvar_in_expr(ExpressionNode* expr, const std::string& gname, int64_t val) {
    if (!expr) return nullptr;
    if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
        if (id->name == gname) {
            return std::make_unique<NumberNode>((uint64_t)val, 32, false, true);
        }
        return std::make_unique<IdentifierNode>(id->name);
    }
    if (auto num = dynamic_cast<NumberNode*>(expr)) {
        return num->clone();
    }
    if (auto ton = dynamic_cast<TypeOpNode*>(expr)) {
        return ton->clone();
    }
    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
        return std::make_unique<BinaryOpNode>(bin->op,
            substitute_genvar_in_expr(bin->lhs.get(), gname, val),
            substitute_genvar_in_expr(bin->rhs.get(), gname, val));
    }
    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        return std::make_unique<UnaryOpNode>(un->op,
            substitute_genvar_in_expr(un->operand.get(), gname, val));
    }
    if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
        return std::make_unique<TernaryOpNode>(
            substitute_genvar_in_expr(ter->condition.get(), gname, val),
            substitute_genvar_in_expr(ter->true_expr.get(), gname, val),
            substitute_genvar_in_expr(ter->false_expr.get(), gname, val));
    }
    if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
        auto node = std::make_unique<IndexSelectNode>(idx->name,
            substitute_genvar_in_expr(idx->msb_expr.get(), gname, val));
        if (idx->index_expr) node->index_expr = substitute_genvar_in_expr(idx->index_expr.get(), gname, val);
        if (idx->lsb_expr) node->lsb_expr = substitute_genvar_in_expr(idx->lsb_expr.get(), gname, val);
        node->is_part_select = idx->is_part_select;
        node->is_plus_colon = idx->is_plus_colon;
        node->is_minus_colon = idx->is_minus_colon;
        node->has_bit_select = idx->has_bit_select;
        if (idx->bit_msb_expr) node->bit_msb_expr = substitute_genvar_in_expr(idx->bit_msb_expr.get(), gname, val);
        if (idx->bit_lsb_expr) node->bit_lsb_expr = substitute_genvar_in_expr(idx->bit_lsb_expr.get(), gname, val);
        for (const auto& ei : idx->extra_indices) {
            node->extra_indices.push_back(substitute_genvar_in_expr(ei.get(), gname, val));
        }
        return node;
    }
    if (auto cat = dynamic_cast<ConcatNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> els;
        for (auto& e : cat->elements) els.push_back(substitute_genvar_in_expr(e.get(), gname, val));
        auto node = std::make_unique<ConcatNode>(std::move(els));
        node->has_select = cat->has_select;
        if (cat->msb_expr) node->msb_expr = substitute_genvar_in_expr(cat->msb_expr.get(), gname, val);
        if (cat->lsb_expr) node->lsb_expr = substitute_genvar_in_expr(cat->lsb_expr.get(), gname, val);
        return node;
    }
    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> els;
        for (auto& e : ucat->elements) els.push_back(substitute_genvar_in_expr(e.get(), gname, val));
        return std::make_unique<UnpackedConcatNode>(std::move(els), ucat->is_pattern);
    }
    if (auto pm = dynamic_cast<PatternMemberNode*>(expr)) {
        return std::make_unique<PatternMemberNode>(pm->member_name, substitute_genvar_in_expr(pm->value.get(), gname, val));
    }
    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) {
        return std::make_unique<ReplicateNode>(
            substitute_genvar_in_expr(rep->count_expr.get(), gname, val),
            substitute_genvar_in_expr(rep->target_expr.get(), gname, val));
    }
    if (auto fn = dynamic_cast<FunctionCallNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> args;
        for (auto& a : fn->args) args.push_back(substitute_genvar_in_expr(a.get(), gname, val));
        return std::make_unique<FunctionCallNode>(fn->func_name, std::move(args), fn->arg_names);
    }
    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> args;
        for (auto& a : smc->args) args.push_back(substitute_genvar_in_expr(a.get(), gname, val));
        return std::make_unique<StaticMethodCallNode>(smc->class_type_name, smc->method_name, std::move(args), smc->arg_names);
    }
    if (auto cst = dynamic_cast<CastNode*>(expr)) {
        return std::make_unique<CastNode>(cst->target_type, substitute_genvar_in_expr(cst->expr.get(), gname, val));
    }
    if (auto scst = dynamic_cast<StaticCastExprNode*>(expr)) {
        return std::make_unique<StaticCastExprNode>(scst->kind, scst->target_width, scst->target_type_name, substitute_genvar_in_expr(scst->expr.get(), gname, val));
    }
    if (auto vin = dynamic_cast<VectorIntrinsicNode*>(expr)) {
        return std::make_unique<VectorIntrinsicNode>(vin->kind, substitute_genvar_in_expr(vin->operand.get(), gname, val));
    }
    if (auto clog = dynamic_cast<Clog2Node*>(expr)) {
        return std::make_unique<Clog2Node>(substitute_genvar_in_expr(clog->operand.get(), gname, val));
    }
    if (auto cbn = dynamic_cast<CountBitsNode*>(expr)) {
        auto t = substitute_genvar_in_expr(cbn->target_expr.get(), gname, val);
        std::vector<std::unique_ptr<ExpressionNode>> c_ctrl;
        for (auto& c : cbn->control_bits) {
            c_ctrl.push_back(substitute_genvar_in_expr(c.get(), gname, val));
        }
        return std::make_unique<CountBitsNode>(std::move(t), std::move(c_ctrl));
    }
    if (auto sfn = dynamic_cast<SFormatfNode*>(expr)) {
        std::vector<std::unique_ptr<ExpressionNode>> args;
        for (auto& a : sfn->args) args.push_back(substitute_genvar_in_expr(a.get(), gname, val));
        return std::make_unique<SFormatfNode>(std::move(args));
    }
    if (auto adqn = dynamic_cast<ArrayDimensionQueryNode*>(expr)) {
        return std::make_unique<ArrayDimensionQueryNode>(
            adqn->kind,
            adqn->target ? substitute_genvar_in_expr(adqn->target.get(), gname, val) : nullptr,
            adqn->type_name_arg
        );
    }
    if (auto abqn = dynamic_cast<ArrayBoundQueryNode*>(expr)) {
        return std::make_unique<ArrayBoundQueryNode>(
            abqn->kind,
            abqn->target ? substitute_genvar_in_expr(abqn->target.get(), gname, val) : nullptr,
            abqn->dimension_expr ? substitute_genvar_in_expr(abqn->dimension_expr.get(), gname, val) : nullptr,
            abqn->type_name_arg
        );
    }
    if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
        auto node = std::make_unique<MemberAccessNode>(ma->var_name, ma->member_name);
        if (ma->index_expr) node->index_expr = substitute_genvar_in_expr(ma->index_expr.get(), gname, val);
        node->has_member_select = ma->has_member_select;
        node->is_part_select = ma->is_part_select;
        node->is_plus_colon = ma->is_plus_colon;
        node->is_minus_colon = ma->is_minus_colon;
        if (ma->member_msb_expr) node->member_msb_expr = substitute_genvar_in_expr(ma->member_msb_expr.get(), gname, val);
        if (ma->member_lsb_expr) node->member_lsb_expr = substitute_genvar_in_expr(ma->member_lsb_expr.get(), gname, val);
        return node;
    }
    return expr->clone();
}

static std::unique_ptr<StatementNode> substitute_genvar_in_stmt(StatementNode* stmt, const std::string& gname, int64_t val) {
    if (!stmt) return nullptr;
    if (auto mem = dynamic_cast<MemAssignNode*>(stmt)) {
        auto node = std::make_unique<MemAssignNode>(mem->mem_name,
            substitute_genvar_in_expr(mem->addr_expr.get(), gname, val),
            substitute_genvar_in_expr(mem->rhs.get(), gname, val),
            mem->is_non_blocking, mem->intra_delay);
        node->has_intra_event = mem->has_intra_event;
        node->intra_edge = mem->intra_edge;
        node->intra_signal = mem->intra_signal;
        node->member_name = mem->member_name;
        return node;
    }
    if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
        auto node = std::make_unique<NonBlockingAssignNode>(nba->target,
            substitute_genvar_in_expr(nba->rhs.get(), gname, val), nba->intra_delay);
        node->bit_idx = substitute_genvar_in_expr(nba->bit_idx.get(), gname, val);
        node->bit_lsb = substitute_genvar_in_expr(nba->bit_lsb.get(), gname, val);
        node->is_plus_colon = nba->is_plus_colon;
        node->is_minus_colon = nba->is_minus_colon;
        node->bit_idx2 = substitute_genvar_in_expr(nba->bit_idx2.get(), gname, val);
        node->bit_lsb2 = substitute_genvar_in_expr(nba->bit_lsb2.get(), gname, val);
        node->is_plus_colon2 = nba->is_plus_colon2;
        node->is_minus_colon2 = nba->is_minus_colon2;
        node->has_intra_event = nba->has_intra_event;
        node->intra_edge = nba->intra_edge;
        node->intra_signal = nba->intra_signal;
        for (const auto& ei : nba->extra_indices) {
            node->extra_indices.push_back(substitute_genvar_in_expr(ei.get(), gname, val));
        }
        return node;
    }
    if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
        auto node = std::make_unique<BlockingAssignNode>(ba->lhs_targets,
            substitute_genvar_in_expr(ba->rhs.get(), gname, val), ba->intra_delay);
        node->bit_idx = substitute_genvar_in_expr(ba->bit_idx.get(), gname, val);
        node->bit_lsb = substitute_genvar_in_expr(ba->bit_lsb.get(), gname, val);
        node->is_plus_colon = ba->is_plus_colon;
        node->is_minus_colon = ba->is_minus_colon;
        node->bit_idx2 = substitute_genvar_in_expr(ba->bit_idx2.get(), gname, val);
        node->bit_lsb2 = substitute_genvar_in_expr(ba->bit_lsb2.get(), gname, val);
        node->is_plus_colon2 = ba->is_plus_colon2;
        node->is_minus_colon2 = ba->is_minus_colon2;
        node->has_intra_event = ba->has_intra_event;
        node->intra_edge = ba->intra_edge;
        node->intra_signal = ba->intra_signal;
        for (const auto& ei : ba->extra_indices) {
            node->extra_indices.push_back(substitute_genvar_in_expr(ei.get(), gname, val));
        }
        return node;
    }
    if (auto ifs = dynamic_cast<IfStatementNode*>(stmt)) {
        auto node = std::make_unique<IfStatementNode>(
            substitute_genvar_in_expr(ifs->condition.get(), gname, val));
        node->modifier = ifs->modifier;
        node->src_file = ifs->src_file;
        node->src_line = ifs->src_line;
        for (auto& s : ifs->then_branch) node->then_branch.push_back(substitute_genvar_in_stmt(s.get(), gname, val));
        for (auto& s : ifs->else_branch) node->else_branch.push_back(substitute_genvar_in_stmt(s.get(), gname, val));
        return node;
    }
    if (auto cs = dynamic_cast<CaseStatementNode*>(stmt)) {
        auto node = std::make_unique<CaseStatementNode>(
            substitute_genvar_in_expr(cs->selector.get(), gname, val), cs->case_type);
        node->modifier = cs->modifier;
        node->src_file = cs->src_file;
        node->src_line = cs->src_line;
        for (const auto& item : cs->items) {
            CaseItem ci;
            ci.is_default = item.is_default;
            if (item.match_expr) ci.match_expr = substitute_genvar_in_expr(item.match_expr.get(), gname, val);
            for (const auto& me : item.match_exprs) {
                ci.match_exprs.push_back(substitute_genvar_in_expr(me.get(), gname, val));
            }
            for (const auto& s : item.statements) {
                ci.statements.push_back(substitute_genvar_in_stmt(s.get(), gname, val));
            }
            node->items.push_back(std::move(ci));
        }
        return node;
    }
    if (auto rcs = dynamic_cast<RandCaseStatementNode*>(stmt)) {
        auto node = std::make_unique<RandCaseStatementNode>();
        node->src_file = rcs->src_file;
        node->src_line = rcs->src_line;
        for (const auto& item : rcs->items) {
            RandCaseItem ci;
            if (item.weight) ci.weight = substitute_genvar_in_expr(item.weight.get(), gname, val);
            if (item.stmt) ci.stmt = substitute_genvar_in_stmt(item.stmt.get(), gname, val);
            node->items.push_back(std::move(ci));
        }
        return node;
    }
    if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
        std::vector<std::unique_ptr<StatementNode>> stmts;
        for (auto& s : blk->statements) stmts.push_back(substitute_genvar_in_stmt(s.get(), gname, val));
        return std::make_unique<BlockStatementNode>(std::move(stmts));
    }
    return stmt->clone();
}

static thread_local std::vector<std::pair<std::string, int64_t>> active_genvars;

void Elaborator::unroll_generate_block(GenerateBlock* blk,
                                       const std::string& current_scope,
                                       const std::string& parent_scope,
                                       const std::string& gname,
                                       int64_t gval,
                                       bool has_genvar,
                                       std::ostream* debug_out) {
    if (!blk) return;

    for (const auto& param : blk->parameters) {
        std::unique_ptr<ExpressionNode> val_expr = param.default_expr ? param.default_expr->clone() : nullptr;
        if (has_genvar && val_expr) {
            val_expr = substitute_genvar_in_expr(val_expr.get(), gname, gval);
        }
        std::string scoped_param = current_scope + "." + param.name;
        if (val_expr) {
            LogicVal lv = eval_const_logic_val(val_expr.get(), current_scope);
            result.param_val_map[scoped_param] = lv;
            result.param_map[scoped_param] = lv.aval;
            if (!param.type_name.empty()) {
                if (const PackedStructType* pst = find_struct_type(param.type_name, current_scope)) {
                    result.var_to_struct_type[scoped_param] = pst->name;
                } else if (const VariableDimMetadata* vdm = Parser::find_type_dim_metadata(param.type_name)) {
                    result.var_dimensions[scoped_param] = *vdm;
                }
            }
        }
    }

    for (const auto& sig : blk->signals) {
        PortNode p = sig.clone();
        if (has_genvar) {
            if (p.msb_expr) p.msb_expr = substitute_genvar_in_expr(p.msb_expr.get(), gname, gval);
            if (p.lsb_expr) p.lsb_expr = substitute_genvar_in_expr(p.lsb_expr.get(), gname, gval);
            if (p.bound1_expr) p.bound1_expr = substitute_genvar_in_expr(p.bound1_expr.get(), gname, gval);
            if (p.bound2_expr) p.bound2_expr = substitute_genvar_in_expr(p.bound2_expr.get(), gname, gval);
            for (auto& udim : p.unpacked_dimensions) {
                if (udim.left_expr) udim.left_expr = substitute_genvar_in_expr(udim.left_expr.get(), gname, gval);
                if (udim.right_expr) udim.right_expr = substitute_genvar_in_expr(udim.right_expr.get(), gname, gval);
            }
            for (auto& pdim : p.packed_dimensions) {
                if (pdim.left_expr) pdim.left_expr = substitute_genvar_in_expr(pdim.left_expr.get(), gname, gval);
                if (pdim.right_expr) pdim.right_expr = substitute_genvar_in_expr(pdim.right_expr.get(), gname, gval);
            }
        }
        uint32_t elem_w = 1;
        if (!p.type_name.empty()) {
            uint32_t tw = 0;
            std::string cur_s = current_scope;
            while (true) {
                std::string cand = cur_s.empty() ? p.type_name : (cur_s + "." + p.type_name);
                if (result.enum_types.count(cand)) { tw = result.enum_types.at(cand).width; break; }
                if (result.struct_types.count(cand)) { tw = result.struct_types.at(cand).total_width; break; }
                if (result.simple_types.count(cand)) { tw = result.simple_types.at(cand).width; break; }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
            }
            if (tw == 0) tw = resolve_type_width(p.type_name);
            if (tw > 0) elem_w = tw;
        }
        uint32_t w = elem_w;
        bool has_explicit_packed = false;
        if (!p.packed_dimensions.empty()) {
            has_explicit_packed = true;
            uint32_t packed_mult = 1;
            for (const auto& pdim : p.packed_dimensions) {
                int64_t b1 = eval_const_signed_val(eval_const_expr(pdim.left_expr.get(), current_scope));
                int64_t b2 = pdim.right_expr ? eval_const_signed_val(eval_const_expr(pdim.right_expr.get(), current_scope)) : 0;
                packed_mult *= (uint32_t)(std::abs(b1 - b2) + 1);
            }
            w = elem_w * packed_mult;
        } else if (p.msb_expr && p.lsb_expr) {
            if (elem_w > 1) {
                w = elem_w;
            } else {
                has_explicit_packed = true;
                int64_t msb = eval_const_signed_val(eval_const_expr(p.msb_expr.get(), current_scope));
                int64_t lsb = eval_const_signed_val(eval_const_expr(p.lsb_expr.get(), current_scope));
                w = (uint32_t)(std::abs(msb - lsb) + 1);
            }
        }

        if (p.is_array) {
            std::vector<ArrayDimInfo> all_dims;
            uint32_t total_depth = 1;
            uint32_t unpacked_cnt = 0;
            if (!p.unpacked_dimensions.empty()) {
                for (const auto& udim : p.unpacked_dimensions) {
                    int64_t b1 = eval_const_signed_val(eval_const_expr(udim.left_expr.get(), current_scope));
                    int64_t b2 = udim.right_expr ? eval_const_signed_val(eval_const_expr(udim.right_expr.get(), current_scope)) : 0;
                    if (udim.is_single) {
                        b2 = b1 > 0 ? (b1 - 1) : 0;
                        b1 = 0;
                    }
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = true;
                    all_dims.push_back(info);
                    total_depth *= (uint32_t)info.size();
                }
            } else {
                int64_t b1 = 0;
                int64_t b2 = 0;
                if (p.bound1_expr && p.bound2_expr) {
                    b1 = eval_const_signed_val(eval_const_expr(p.bound1_expr.get(), current_scope));
                    b2 = eval_const_signed_val(eval_const_expr(p.bound2_expr.get(), current_scope));
                } else if (p.bound1_expr) {
                    uint32_t d = (uint32_t)eval_const_expr(p.bound1_expr.get(), current_scope);
                    b1 = 0;
                    b2 = d > 0 ? (int64_t)(d - 1) : 0;
                }
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = true;
                all_dims.push_back(info);
                total_depth = (uint32_t)info.size();
            }
            unpacked_cnt = (uint32_t)all_dims.size();

            if (!p.packed_dimensions.empty()) {
                for (const auto& pdim : p.packed_dimensions) {
                    int64_t b1 = (int64_t)eval_const_expr(pdim.left_expr.get(), current_scope);
                    int64_t b2 = pdim.right_expr ? (int64_t)eval_const_expr(pdim.right_expr.get(), current_scope) : 0;
                    ArrayDimInfo info;
                    info.left = b1;
                    info.right = b2;
                    info.is_unpacked = false;
                    all_dims.push_back(info);
                }
            } else if (p.msb_expr) {
                int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), current_scope);
                int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), current_scope) : 0;
                ArrayDimInfo info;
                info.left = b1;
                info.right = b2;
                info.is_unpacked = false;
                all_dims.push_back(info);
            } else if (p.type_name == "int" || p.type_name == "integer") {
                all_dims.push_back({31, 0, false, false, false});
            } else if (p.type_name == "byte") {
                all_dims.push_back({7, 0, false, false, false});
            } else if (p.type_name == "shortint") {
                all_dims.push_back({15, 0, false, false, false});
            } else if (p.type_name == "longint" || p.type_name == "time") {
                all_dims.push_back({63, 0, false, false, false});
            }

            std::string mem_scope = current_scope + "." + p.name;
            int64_t b1_first = all_dims.empty() ? 0 : all_dims[0].left;
            int64_t b2_first = all_dims.empty() ? 0 : all_dims[0].right;
            MemoryArray marr(mem_scope, w, total_depth, b1_first, b2_first);
            if (p.type_name == "real" || p.type_name == "shortreal") {
                marr.is_real = true;
                for (auto& wrd : marr.words) wrd = LogicVal(0.0);
            }
            marr.dimensions = all_dims;
            marr.unpacked_dims_count = unpacked_cnt;
            for (const auto& d : all_dims) {
                if (!d.is_unpacked) {
                    marr.packed_lsb = std::min(d.left, d.right);
                    break;
                }
            }
            result.memory_map[mem_scope] = marr;

            VariableDimMetadata vdm;
            vdm.name = mem_scope;
            vdm.dimensions = all_dims;
            vdm.unpacked_dims = unpacked_cnt;
            vdm.is_vector_or_array = true;
            result.var_dimensions[mem_scope] = vdm;
            result.var_dimensions[p.name] = vdm;

            if (debug_out) {
                *debug_out << "     * Generated Memory allocated: " << mem_scope 
                           << " [" << w << "-bit x " << total_depth << " words]\n";
            }
        } else {
            std::string full_name = current_scope + "." + p.name;
            size_t nid = get_or_create_net(full_name, w, p.is_signed, p.net_kind);
            result.netlist[nid].value = LogicVal::make_x(w);
            result.netlist[nid].prev_value = LogicVal::make_x(w);

            VariableDimMetadata svdm;
            svdm.name = full_name;
            if (!p.packed_dimensions.empty()) {
                for (const auto& pdim : p.packed_dimensions) {
                    int64_t b1 = (int64_t)eval_const_expr(pdim.left_expr.get(), current_scope);
                    int64_t b2 = pdim.right_expr ? (int64_t)eval_const_expr(pdim.right_expr.get(), current_scope) : 0;
                    svdm.dimensions.push_back({b1, b2, false, false, false});
                }
                if (elem_w > 1) {
                    svdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
                }
                svdm.is_vector_or_array = true;
            } else if (p.msb_expr) {
                int64_t b1 = (int64_t)eval_const_expr(p.msb_expr.get(), current_scope);
                int64_t b2 = p.lsb_expr ? (int64_t)eval_const_expr(p.lsb_expr.get(), current_scope) : 0;
                svdm.dimensions.push_back({b1, b2, false, false, false});
                if (elem_w > 1) {
                    svdm.dimensions.push_back({(int64_t)(elem_w - 1), 0, false, false, false});
                }
                svdm.is_vector_or_array = true;
            } else if (w > 1) {
                svdm.dimensions.push_back({(int64_t)(w - 1), 0, false, false, false});
                svdm.is_vector_or_array = true;
            }
            if (svdm.is_vector_or_array) {
                result.var_dimensions[full_name] = svdm;
                result.var_dimensions[p.name] = svdm;
            }

            if (debug_out) {
                *debug_out << "     * Generated Net allocated: " << full_name << " [" << w << "-bit]\n";
            }
        }
    }

    auto resolve_gen_net_id = [&](const std::string& start_scope, const std::string& name) -> size_t {
        std::string cur_s = start_scope;
        auto brk = name.find('[');
        std::string iface_base = (brk != std::string::npos) ? name.substr(0, brk) : "";
        std::string iface_rest = (brk != std::string::npos) ? name.substr(brk) : "";
        while (true) {
            std::string cand = cur_s.empty() ? name : (cur_s + "." + name);
            auto it = result.net_map.find(cand);
            if (it != result.net_map.end()) return it->second;
            if (!iface_base.empty()) {
                std::string pkey = cur_s.empty() ? iface_base : (cur_s + "." + iface_base);
                auto ipm = result.interface_port_map.find(pkey);
                if (ipm != result.interface_port_map.end()) {
                    std::string mapped = ipm->second + iface_rest;
                    auto it_m = result.net_map.find(mapped);
                    if (it_m != result.net_map.end()) return it_m->second;
                }
            }
            if (cur_s.empty()) break;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        return (size_t)-1;
    };
    auto resolve_gen_mem_name = [&](const std::string& start_scope, const std::string& name) -> std::string {
        std::string cur_s = start_scope;
        while (true) {
            std::string cand = cur_s.empty() ? name : (cur_s + "." + name);
            if (result.memory_map.find(cand) != result.memory_map.end()) return cand;
            if (cur_s.empty()) break;
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        return "";
    };

    for (const auto& ca : blk->continuous_assigns) {
        auto ca_copy = ca->clone();
        if (!active_genvars.empty()) {
            for (auto it = active_genvars.rbegin(); it != active_genvars.rend(); ++it) {
                if (ca_copy->target_index_expr) ca_copy->target_index_expr = substitute_genvar_in_expr(ca_copy->target_index_expr.get(), it->first, it->second);
                if (ca_copy->rhs) ca_copy->rhs = substitute_genvar_in_expr(ca_copy->rhs.get(), it->first, it->second);
            }
        } else if (has_genvar) {
            if (ca_copy->target_index_expr) {
                ca_copy->target_index_expr = substitute_genvar_in_expr(ca_copy->target_index_expr.get(), gname, gval);
            }
            if (ca_copy->rhs) {
                ca_copy->rhs = substitute_genvar_in_expr(ca_copy->rhs.get(), gname, gval);
            }
        }
        if (!ca_copy->concat_targets.empty()) {
            auto concat_rhs = dynamic_cast<ConcatNode*>(ca_copy->rhs.get());
            if (concat_rhs && concat_rhs->elements.size() == ca_copy->concat_targets.size()) {
                for (size_t i = 0; i < ca_copy->concat_targets.size(); ++i) {
                    const auto& tname = ca_copy->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if (i < ca_copy->concat_target_exprs.size() && ca_copy->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca_copy->concat_target_exprs[i].get(), current_scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        size_t tid = resolve_gen_net_id(current_scope, tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, concat_rhs->elements[i]->clone());
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({current_scope, t_slice, rhs_ptr});
                }
            } else {
                uint32_t cur_offset = 0;
                for (int i = (int)ca_copy->concat_targets.size() - 1; i >= 0; --i) {
                    const auto& tname = ca_copy->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if ((size_t)i < ca_copy->concat_target_exprs.size() && ca_copy->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca_copy->concat_target_exprs[i].get(), current_scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        size_t tid = resolve_gen_net_id(current_scope, tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    size_t tid = t_slice.net_id;
                    uint32_t target_offset = t_slice.offset;
                    uint32_t w = t_slice.width;

                    std::unique_ptr<ExpressionNode> elem_rhs = nullptr;
                    if (auto id_node = dynamic_cast<IdentifierNode*>(ca_copy->rhs.get())) {
                        if (w == 1) {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name, std::make_unique<NumberNode>(cur_offset, 32));
                        } else {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name,
                                std::make_unique<NumberNode>(cur_offset + w - 1, 32),
                                std::make_unique<NumberNode>(cur_offset, 32));
                        }
                    } else {
                        std::unique_ptr<ExpressionNode> shifted = ca_copy->rhs->clone();
                        if (cur_offset > 0) {
                            shifted = std::make_unique<BinaryOpNode>(">>", std::move(shifted), std::make_unique<NumberNode>(cur_offset, 32));
                        }
                        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                        elem_rhs = std::make_unique<BinaryOpNode>("&", std::move(shifted), std::make_unique<NumberNode>(mask, w));
                    }
                    cur_offset += w;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, std::move(elem_rhs));
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({current_scope, {tid, target_offset, w}, rhs_ptr});
                }
            }
            continue;
        }
        if (ca_copy->target_index_expr) {
            size_t tid = resolve_gen_net_id(current_scope, ca_copy->target_name);
            if (tid == (size_t)-1) {
                std::string tname = ca_copy->target_name;
                size_t dot_pos = tname.rfind('.');
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    tid = resolve_gen_net_id(current_scope, base);
                    if (tid != (size_t)-1) break;
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
            if (tid == (size_t)-1 && !ca_copy->member_name.empty()) {
                try {
                    ExpressionNode* idx_expr_to_eval = ca_copy->target_index_expr.get();
                    if (auto idx_sel = dynamic_cast<IndexSelectNode*>(idx_expr_to_eval)) {
                        if (idx_sel->msb_expr) idx_expr_to_eval = idx_sel->msb_expr.get();
                    }
                    uint64_t inst_idx = eval_const_expr(idx_expr_to_eval, current_scope);
                    std::string inst_net = ca_copy->target_name + "[" + std::to_string(inst_idx) + "]." + ca_copy->member_name;
                    size_t inst_nid = resolve_gen_net_id(current_scope, inst_net);
                    if (inst_nid != (size_t)-1) {
                        NetSliceRef slice{inst_nid, 0, result.netlist[inst_nid].width};
                        if (ca_copy->has_member_select && ca_copy->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca_copy->member_msb_expr.get(), current_scope);
                            uint64_t b_lsb = ca_copy->member_lsb_expr ? eval_const_expr(ca_copy->member_lsb_expr.get(), current_scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb;
                            slice.width = sub_w;
                        }
                        auto rhs_ptr = ca_copy->rhs.get();
                        result.generated_continuous_assigns.push_back(std::move(ca_copy));
                        result.continuous_assigns.push_back({current_scope, slice, rhs_ptr});
                        continue;
                    }
                } catch (...) {}
            }
            if (tid != (size_t)-1) {
                NetSliceRef slice{tid, 0, 1};
                uint32_t d1_width = 1;
                int64_t base_low = 0;
                std::string full_name = result.netlist[tid].name;
                auto it_vdm = result.var_dimensions.find(full_name);
                if (it_vdm == result.var_dimensions.end()) it_vdm = result.var_dimensions.find(ca_copy->target_name);
                if (it_vdm == result.var_dimensions.end() && tid != (size_t)-1 && !result.netlist[tid].type_name.empty()) {
                    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(result.netlist[tid].type_name);
                    if (tmeta && !tmeta->dimensions.empty()) {
                        VariableDimMetadata vdm = *tmeta;
                        vdm.name = full_name;
                        result.var_dimensions[full_name] = vdm;
                        it_vdm = result.var_dimensions.find(full_name);
                    }
                }

        if (it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    base_low = it_vdm->second.dimensions[0].low();
                    if (it_vdm->second.dimensions.size() > 1) {
                        d1_width = 1;
                        for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                            d1_width *= (uint32_t)it_vdm->second.dimensions[k].size();
                        }
                    } else if (it_vdm->second.dimensions[0].size() > 0 && result.netlist[tid].width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                        d1_width = result.netlist[tid].width / (uint32_t)it_vdm->second.dimensions[0].size();
                    }
                }
                if (auto idx_node = dynamic_cast<IndexSelectNode*>(ca_copy->target_index_expr.get())) {
                    slice = resolve_slice_ref(idx_node, current_scope);
                } else {
                    uint64_t off = eval_const_expr(ca_copy->target_index_expr.get(), current_scope);
                    if (base_low > 0 && off >= (uint64_t)base_low) off -= (uint64_t)base_low;
                    slice = {tid, (uint32_t)(off * d1_width), d1_width};
                }
                if (!ca_copy->member_name.empty()) {
                    uint32_t m_off = 0;
                    uint32_t m_len = slice.width;
                    int64_t m_lsb = 0;
                    uint32_t m_ew = 1;
                    int64_t m_olow = 0;
                    if (resolve_struct_member_slice(tid, ca_copy->member_name, current_scope, m_off, m_len, m_lsb, &m_ew, &m_olow)) {
                        slice.offset += m_off;
                        slice.width = m_len;
                        if (ca_copy->has_member_select && ca_copy->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca_copy->member_msb_expr.get(), current_scope);
                            uint64_t b_lsb = ca_copy->member_lsb_expr ? eval_const_expr(ca_copy->member_lsb_expr.get(), current_scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            int64_t base_olow = (m_ew > 1) ? m_olow : m_lsb;
                            if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb * m_ew;
                            slice.width = sub_w * m_ew;
                        }
                    }
                }
                auto rhs_ptr = ca_copy->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(ca_copy));
                result.continuous_assigns.push_back({current_scope, slice, rhs_ptr});
            } else {
                std::string mem_target = resolve_gen_mem_name(current_scope, ca_copy->target_name);
                if (!mem_target.empty()) {
                    uint32_t bit_off = 0, bit_w = 0;
                    if (auto idx = dynamic_cast<IndexSelectNode*>(ca_copy->target_index_expr.get())) {
                        if (idx->has_bit_select && idx->bit_msb_expr) {
                            try {
                                uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), current_scope);
                                uint64_t b_lsb = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), current_scope) : b_msb;
                                if (idx->is_plus_colon) {
                                    bit_off = (uint32_t)b_msb;
                                    bit_w = (uint32_t)b_lsb;
                                } else if (idx->is_minus_colon) {
                                    bit_off = (uint32_t)(b_msb - b_lsb + 1);
                                    bit_w = (uint32_t)b_lsb;
                                } else {
                                    bit_off = (uint32_t)std::min(b_msb, b_lsb);
                                    bit_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                                }
                            } catch (...) {}
                        }
                    }
                    result.memory_continuous_assigns.push_back({current_scope, ca_copy->target_name, std::move(ca_copy->target_index_expr), std::move(ca_copy->rhs), ca_copy->member_name, bit_off, bit_w});
                }
            }
        } else {
            size_t tid = (size_t)-1;
            std::string effective_member = ca_copy->member_name;
            std::string full_combined = effective_member.empty() ? ca_copy->target_name : (ca_copy->target_name + "." + effective_member);
            size_t direct_id = get_net_id(current_scope, full_combined);
            if (direct_id != (size_t)-1) {
                tid = direct_id;
                effective_member = "";
            } else {
                std::string tname = full_combined;
                size_t dot_pos = tname.rfind('.');
                std::string memb = "";
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    memb = tname.substr(dot_pos + 1);
                    size_t bid = get_net_id(current_scope, base);
                    if (bid != (size_t)-1) {
                        tid = bid;
                        effective_member = memb;
                        break;
                    }
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
            if (tid != (size_t)-1) {
                uint32_t off = 0;
                uint32_t len = result.netlist[tid].width;
                int64_t memb_lsb = 0;
                uint32_t memb_ew = 1;
                int64_t memb_olow = 0;
                if (!effective_member.empty()) {
                    resolve_struct_member_slice(tid, effective_member, current_scope, off, len, memb_lsb, &memb_ew, &memb_olow);
                }
                if (ca_copy->has_member_select && ca_copy->member_msb_expr) {
                    uint64_t b_msb = eval_const_expr(ca_copy->member_msb_expr.get(), current_scope);
                    uint64_t b_lsb = ca_copy->member_lsb_expr ? eval_const_expr(ca_copy->member_lsb_expr.get(), current_scope) : b_msb;
                    uint64_t sub_lsb = std::min(b_msb, b_lsb);
                    int64_t base_olow = (memb_ew > 1) ? memb_olow : memb_lsb;
                    if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                    uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                    off += (uint32_t)sub_lsb * memb_ew;
                    len = sub_w * memb_ew;
                }
                auto rhs_ptr = ca_copy->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(ca_copy));
                result.continuous_assigns.push_back({current_scope, {tid, off, len}, rhs_ptr});
            } else {
                std::string mem_target = resolve_gen_mem_name(current_scope, ca_copy->target_name);
                if (!mem_target.empty()) {
                    auto& mem = result.memory_map.at(mem_target);
                    uint32_t depth = mem.depth;
                    if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca_copy->rhs.get())) {
                        if (ucn->is_pattern && !ucn->elements.empty()) {
                            bool all_pos = true;
                            for (const auto& elem : ucn->elements) {
                                if (dynamic_cast<PatternMemberNode*>(elem.get())) {
                                    all_pos = false;
                                    break;
                                }
                            }
                            if (all_pos && ucn->elements.size() != depth) {
                                throw std::runtime_error("Number of elements in array assignment pattern does not match array size for '" + ca_copy->target_name + "' per IEEE 1800-2023 10.9");
                            }
                        }
                    }
                    for (uint32_t k = 0; k < depth; ++k) {
                        auto idx_node = std::make_unique<NumberNode>(k, 32);
                        std::unique_ptr<ExpressionNode> rhs_elem = nullptr;
                        if (auto id_rhs = dynamic_cast<IdentifierNode*>(ca_copy->rhs.get())) {
                            rhs_elem = std::make_unique<IndexSelectNode>(id_rhs->name, std::make_unique<NumberNode>(k, 32));
                        } else if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca_copy->rhs.get())) {
                            if (k < ucn->elements.size()) {
                                rhs_elem = ucn->elements[k]->clone();
                            } else {
                                rhs_elem = ca_copy->rhs->clone();
                            }
                        } else {
                            rhs_elem = ca_copy->rhs->clone();
                        }
                        result.memory_continuous_assigns.push_back({current_scope, ca_copy->target_name, std::move(idx_node), std::move(rhs_elem), ca_copy->member_name});
                    }
                }
            }
        }
    }

    for (const auto& proc : blk->processes) {
        auto proc_copy = proc->clone();
        if (has_genvar) {
            for (size_t i = 0; i < proc_copy->body.size(); ++i) {
                proc_copy->body[i] = substitute_genvar_in_stmt(proc_copy->body[i].get(), gname, gval);
            }
        }
        if (proc_copy->type == ProcessType::SEQUENTIAL && !proc_copy->sensitivity_list.empty()) {
            bool all_events = true;
            for (const auto& sens : proc_copy->sensitivity_list) {
                std::string scoped_sig = current_scope.empty() ? sens.signal_name : (current_scope + "." + sens.signal_name);
                if (result.named_event_map.find(scoped_sig) == result.named_event_map.end() &&
                    result.named_event_map.find(sens.signal_name) == result.named_event_map.end()) {
                    all_events = false;
                    break;
                }
            }
            if (all_events) {
                proc_copy->type = ProcessType::ALWAYS;
                std::vector<std::unique_ptr<StatementNode>> new_body;
                new_body.push_back(std::make_unique<EventControlStatementNode>(proc_copy->sensitivity_list[0].edge, proc_copy->sensitivity_list[0].signal_name));
                for (auto& s : proc_copy->body) {
                    new_body.push_back(std::move(s));
                }
                proc_copy->body = std::move(new_body);
                proc_copy->sensitivity_list.clear();
            }
        }
        if (proc_copy->type == ProcessType::ALWAYS && proc_copy->sensitivity_list.empty()) {
            bool has_timing = false;
            for (const auto& s : proc_copy->body) {
                if (stmt_has_timing_control(s.get())) { has_timing = true; break; }
            }
            if (!has_timing) {
                throw std::runtime_error("error: always process does not have any delay. A runtime infinite loop will occur. Elaboration failed");
            }
        }
        BoundProcess bp(current_scope, proc_copy.get(), 0, false);
        if (current_module) {
            bp.module_wildcard_imports = current_module->wildcard_imports;
            bp.module_explicit_imports = current_module->explicit_imports;
        }
        bp.pid = result.processes.size();
        result.generated_processes.push_back(std::move(proc_copy));
        bp.proc = result.generated_processes.back().get();
        for (const auto& s : bp.proc->body) {
            if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                if (!blk->name.empty()) bp.named_blocks.push_back(blk->name);
            }
        }
        result.processes.push_back(std::move(bp));
    }

    for (const auto& inst : blk->instantiations) {
        auto inst_copy = inst->clone();
        if (has_genvar) {
            for (auto& po : inst_copy->param_overrides) {
                if (po.expr) po.expr = substitute_genvar_in_expr(po.expr.get(), gname, gval);
            }
            for (auto& conn : inst_copy->connections) {
                if (conn.expr) conn.expr = substitute_genvar_in_expr(conn.expr.get(), gname, gval);
            }
        }
        if (current_module_defs) {
            elaborate_instantiation_node(inst_copy.get(), current_scope, *current_module_defs, debug_out);
        }
    }

    elaborate_generate_sva(result, blk, current_module, current_scope);

    for (const auto& gen_ast : blk->nested_generates) {
        unroll_generate_node(gen_ast.get(), current_scope, gname, gval, has_genvar, debug_out);
    }
}

void Elaborator::unroll_generate_node(ASTNode* node,
                                      const std::string& scope,
                                      const std::string& parent_gname,
                                      int64_t parent_gval,
                                      bool has_parent_gvar,
                                      std::ostream* debug_out) {
    if (auto loop = dynamic_cast<LoopGenerateNode*>(node)) {
        auto init_expr = has_parent_gvar ? substitute_genvar_in_expr(loop->init_expr.get(), parent_gname, parent_gval) : loop->init_expr->clone();
        int64_t val = (int64_t)eval_const_expr(init_expr.get(), scope);
        std::string gname = loop->genvar_name;

        int loop_count = 0;
        while (true) {
            auto cond_e = substitute_genvar_in_expr(loop->cond_expr.get(), gname, val);
            if (has_parent_gvar) cond_e = substitute_genvar_in_expr(cond_e.get(), parent_gname, parent_gval);
            uint64_t cval = 0;
            try {
                cval = eval_const_expr(cond_e.get(), scope);
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string("[CAS-DTINPCIL] Dynamic type in non-procedural context: generate condition cannot be evaluated as elaboration-time constant per IEEE 1800-2023 section 27.5: ") + e.what());
            }
            if (++loop_count > 100000) {
                throw std::runtime_error("Generate loop exceeded 100000 iterations: " + gname + " in " + scope);
            }
            if (cval == 0) break;

            std::string iter_label = loop->block_label.empty() ? ("genblk" + std::to_string(val)) : (loop->block_label + "[" + std::to_string(val) + "]");
            std::string iter_scope = scope + "." + iter_label;
            result.param_map[iter_scope + "." + gname] = (uint64_t)val;
            result.param_val_map[iter_scope + "." + gname] = LogicVal::make_known(32, (uint64_t)val);

            active_genvars.push_back({gname, val});
            unroll_generate_block(loop->body.get(), iter_scope, scope, gname, val, true, debug_out);
            active_genvars.pop_back();

            // Step
            if (loop->step_op == "++") {
                val++;
            } else if (loop->step_op == "--") {
                val--;
            } else if (loop->step_op == "+=") {
                auto se = substitute_genvar_in_expr(loop->step_expr.get(), gname, val);
                if (has_parent_gvar) se = substitute_genvar_in_expr(se.get(), parent_gname, parent_gval);
                val += (int64_t)eval_const_expr(se.get(), scope);
            } else if (loop->step_op == "-=") {
                auto se = substitute_genvar_in_expr(loop->step_expr.get(), gname, val);
                if (has_parent_gvar) se = substitute_genvar_in_expr(se.get(), parent_gname, parent_gval);
                val -= (int64_t)eval_const_expr(se.get(), scope);
            } else if (loop->step_op == "=") {
                auto se = substitute_genvar_in_expr(loop->step_expr.get(), gname, val);
                if (has_parent_gvar) se = substitute_genvar_in_expr(se.get(), parent_gname, parent_gval);
                val = (int64_t)eval_const_expr(se.get(), scope);
            }
        }
    } else if (auto if_node = dynamic_cast<IfGenerateNode*>(node)) {
        auto cond_e = has_parent_gvar ? substitute_genvar_in_expr(if_node->cond_expr.get(), parent_gname, parent_gval) : if_node->cond_expr->clone();
        uint64_t cval = 0;
        try {
            cval = eval_const_expr(cond_e.get(), scope);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string("[CAS-DTINPCIL] Dynamic type in non-procedural context: generate condition cannot be evaluated as elaboration-time constant per IEEE 1800-2023 section 27.5: ") + e.what());
        }
        if (cval != 0) {
            std::string sub_scope = if_node->then_label.empty() ? scope : (scope + "." + if_node->then_label);
            unroll_generate_block(if_node->then_block.get(), sub_scope, scope, parent_gname, parent_gval, has_parent_gvar, debug_out);
        } else if (if_node->has_else) {
            std::string sub_scope = if_node->else_label.empty() ? scope : (scope + "." + if_node->else_label);
            unroll_generate_block(if_node->else_block.get(), sub_scope, scope, parent_gname, parent_gval, has_parent_gvar, debug_out);
        }
    } else if (auto case_node = dynamic_cast<CaseGenerateNode*>(node)) {
        auto sel_e = has_parent_gvar ? substitute_genvar_in_expr(case_node->select_expr.get(), parent_gname, parent_gval) : case_node->select_expr->clone();
        uint64_t sel_val = 0;
        try {
            sel_val = eval_const_expr(sel_e.get(), scope);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string("[CAS-DTINPCIL] Dynamic type in non-procedural context: generate condition cannot be evaluated as elaboration-time constant per IEEE 1800-2023 section 27.5: ") + e.what());
        }
        bool matched = false;
        for (const auto& item : case_node->items) {
            if (!item.is_default) {
                for (const auto& me : item.match_exprs) {
                    auto me_sub = has_parent_gvar ? substitute_genvar_in_expr(me.get(), parent_gname, parent_gval) : me->clone();
                    if (eval_const_expr(me_sub.get(), scope) == sel_val) {
                        matched = true;
                        std::string sub_scope = item.label.empty() ? scope : (scope + "." + item.label);
                        unroll_generate_block(item.block.get(), sub_scope, scope, parent_gname, parent_gval, has_parent_gvar, debug_out);
                        break;
                    }
                }
                if (matched) break;
            }
        }
        if (!matched) {
            for (const auto& item : case_node->items) {
                if (item.is_default) {
                    std::string sub_scope = item.label.empty() ? scope : (scope + "." + item.label);
                    unroll_generate_block(item.block.get(), sub_scope, scope, parent_gname, parent_gval, has_parent_gvar, debug_out);
                    break;
                }
            }
        }
    }
}

void Elaborator::elaborate_instantiation_node(InstantiationNode* inst, const std::string& scope,
                                             const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                             std::ostream* debug_out) {
    std::string child_scope = scope + "." + inst->instance_name;
        valid_instance_paths.insert(child_scope);
        valid_instance_paths.insert(inst->instance_name);

        std::string effective_mod_type = inst->module_type;

        // Check instance rebinding
        auto inst_rule_it = active_instance_cell_map.find(child_scope);
        if (inst_rule_it != active_instance_cell_map.end()) {
            effective_mod_type = inst_rule_it->second;
            if (debug_out) {
                *debug_out << "     [Config Rebind] Instance '" << child_scope 
                           << "' rebound: '" << inst->module_type << "' -> '" << effective_mod_type << "'\n";
            }
        } else {
            std::string rel_scope = child_scope;
            auto dot_pos = rel_scope.find('.');
            if (dot_pos != std::string::npos) {
                rel_scope = rel_scope.substr(dot_pos + 1);
            }
            inst_rule_it = active_instance_cell_map.find(rel_scope);
            if (inst_rule_it != active_instance_cell_map.end()) {
                effective_mod_type = inst_rule_it->second;
                if (debug_out) {
                    *debug_out << "     [Config Rebind] Instance '" << rel_scope 
                               << "' rebound: '" << inst->module_type << "' -> '" << effective_mod_type << "'\n";
                }
            } else {
                auto cell_rule_it = active_cell_rebind_map.find(inst->module_type);
                if (cell_rule_it != active_cell_rebind_map.end()) {
                    effective_mod_type = cell_rule_it->second;
                    if (debug_out) {
                        *debug_out << "     [Config Rebind] Cell '" << inst->module_type 
                                   << "' rebound globally -> '" << effective_mod_type << "'\n";
                    }
                }
            }
        }

        if (module_defs.find(effective_mod_type) == module_defs.end()) {
            static const std::unordered_set<std::string> switch_primitives = {
                "pmos", "nmos", "cmos", "rpmos", "rnmos", "rcmos",
                "tran", "tranif0", "tranif1", "rtran", "rtranif0", "rtranif1",
                "pullup", "pulldown"
            };
            if (switch_primitives.count(effective_mod_type)) {
                if (inst->connections.size() >= 2 && inst->connections[0].expr && inst->connections[1].expr) {
                    auto out_ref = resolve_slice_ref(inst->connections[0].expr.get(), scope);
                    auto in_expr = inst->connections[1].expr->clone();
                    auto* rhs_ptr = in_expr.get();
                    auto new_ca = std::make_unique<ContinuousAssignNode>("", std::move(in_expr));
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, out_ref, rhs_ptr});
                }
                return;
            }
            if (Parser::global_udp_defs.find(effective_mod_type) != Parser::global_udp_defs.end()) {
                GateInstance gi;
                gi.type = GateType::UDP;
                gi.scope = scope;
                gi.instance_name = inst->instance_name;
                gi.udp_name = effective_mod_type;
                if (!inst->connections.empty() && inst->connections[0].expr) {
                    gi.out_target = resolve_slice_ref(inst->connections[0].expr.get(), scope);
                    for (size_t i = 1; i < inst->connections.size(); ++i) {
                        if (inst->connections[i].expr) gi.in_exprs.push_back(inst->connections[i].expr.get());
                    }
                }
                result.gates.push_back(gi);
                return;
            }
            throw std::runtime_error("Undefined module type instantiated: " + effective_mod_type);
        }
        ModuleNode* submod = module_defs.at(effective_mod_type);

        if (submod->is_interface) {
            result.interface_instances.insert(child_scope);
            if (debug_out) {
                *debug_out << "     * Interface instantiated: " << child_scope 
                           << " (" << submod->name << ")\n";
            }
        }

        // Pre-populate interface_port_map before elaborating submod so generate blocks inside submod can resolve interface array ports
        for (size_t ci = 0; ci < inst->connections.size(); ++ci) {
            const auto& conn = inst->connections[ci];
            if (!conn.expr || conn.port_name == "*") continue;
            std::string tpn = conn.port_name.empty() ? (ci < submod->ports.size() ? submod->ports[ci].name : "") : conn.port_name;
            if (tpn.empty()) continue;
            PortNode* fp = nullptr;
            for (auto& p : submod->ports) {
                if (p.name == tpn) { fp = &p; break; }
            }
            bool is_if = false;
            if (fp) {
                if (fp->is_interface || fp->direction == "interface" || !fp->interface_type_name.empty()) is_if = true;
                else if (!fp->type_name.empty()) {
                    std::string bt = fp->type_name;
                    auto dp = bt.find('.');
                    if (dp != std::string::npos) bt = bt.substr(0, dp);
                    if (module_defs.count(bt) && module_defs.at(bt)->is_interface) is_if = true;
                }
            }
            if (is_if) {
                std::string a_name;
                if (auto id = dynamic_cast<IdentifierNode*>(conn.expr.get())) a_name = id->name;
                else if (auto mem = dynamic_cast<MemberAccessNode*>(conn.expr.get())) {
                    a_name = mem->var_name;
                    if (mem->index_expr) {
                        try { a_name += "[" + std::to_string(eval_const_expr(mem->index_expr.get(), scope)) + "]"; } catch (...) {}
                    }
                } else if (auto idx = dynamic_cast<IndexSelectNode*>(conn.expr.get())) {
                    a_name = idx->name;
                    if (idx->msb_expr) {
                        try { a_name += "[" + std::to_string(eval_const_expr(idx->msb_expr.get(), scope)) + "]"; } catch (...) {}
                    }
                }
                if (!a_name.empty()) {
                    std::string pkey = scope.empty() ? a_name : (scope + "." + a_name);
                    std::string bt = (result.interface_port_map.count(pkey)) ? result.interface_port_map.at(pkey) : pkey;
                    result.interface_port_map[child_scope + "." + tpn] = bt;
                }
            }
        }

        elaborate_module(submod, child_scope, module_defs, &inst->param_overrides, scope, debug_out);

        // Expand IEEE 1800-2023 §23.3.2.4 wildcard .* port connections
        bool has_wildcard = false;
        std::unordered_set<std::string> explicit_ports;
        for (const auto& conn : inst->connections) {
            if (conn.port_name == "*") {
                has_wildcard = true;
            } else {
                explicit_ports.insert(conn.port_name);
            }
        }
        if (has_wildcard) {
            std::vector<PortConnection> expanded_conns;
            for (auto& conn : inst->connections) {
                if (conn.port_name != "*") {
                    expanded_conns.push_back(std::move(conn));
                }
            }
            auto candidate_exists = [&](const std::string& name) -> bool {
                std::string cur_s = scope;
                while (true) {
                    std::string cand = cur_s.empty() ? name : (cur_s + "." + name);
                    if (result.net_map.find(cand) != result.net_map.end() ||
                        result.interface_instances.find(cand) != result.interface_instances.end() ||
                        result.interface_port_map.find(cand) != result.interface_port_map.end() ||
                        result.memory_map.find(cand) != result.memory_map.end() ||
                        result.assoc_array_map.find(cand) != result.assoc_array_map.end() ||
                        result.dynamic_array_map.find(cand) != result.dynamic_array_map.end()) {
                        return true;
                    }
                    if (cur_s.empty()) break;
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                }
                return false;
            };

            for (const auto& p : submod->ports) {
                if (explicit_ports.find(p.name) == explicit_ports.end()) {
                    if (candidate_exists(p.name)) {
                        expanded_conns.push_back({p.name, std::make_unique<IdentifierNode>(p.name)});
                    } else if (!p.default_value) {
                        throw std::runtime_error("[CAS-PORT] Port '" + p.name + "' cannot be connected by .* because no variable or net of that name exists in instantiating scope per IEEE 1800-2023 §23.3.2.4");
                    }
                }
            }
            inst->connections = std::move(expanded_conns);
        }

        for (size_t conn_idx = 0; conn_idx < inst->connections.size(); ++conn_idx) {
            auto& conn = inst->connections[conn_idx];
            if (conn.is_implicit_name_only) {
                auto candidate_exists_here = [&](const std::string& name) -> bool {
                    std::string cur_s = scope;
                    while (true) {
                        std::string cand = cur_s.empty() ? name : (cur_s + "." + name);
                        if (result.net_map.find(cand) != result.net_map.end() ||
                            result.interface_instances.find(cand) != result.interface_instances.end() ||
                            result.interface_port_map.find(cand) != result.interface_port_map.end() ||
                            result.memory_map.find(cand) != result.memory_map.end() ||
                            result.assoc_array_map.find(cand) != result.assoc_array_map.end() ||
                            result.dynamic_array_map.find(cand) != result.dynamic_array_map.end()) {
                            return true;
                        }
                        if (cur_s.empty()) break;
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    return false;
                };
                if (!candidate_exists_here(conn.port_name)) {
                    throw std::runtime_error("[CAS-PORT] Port '" + conn.port_name + "' cannot be connected by .name because no variable or net of that name exists in instantiating scope per IEEE 1800-2023 §23.3.2.3");
                }
            }
            std::string target_port_name;
            if (inst->is_positional) {
                if (conn_idx >= submod->ports.size()) {
                    throw std::runtime_error("Positional connection out of bounds in " + inst->instance_name);
                }
                target_port_name = submod->ports[conn_idx].name;
            } else {
                target_port_name = conn.port_name;
            }

            PortNode* formal_p = nullptr;
            for (auto& p : submod->ports) {
                if (p.name == target_port_name) {
                    formal_p = &p;
                    break;
                }
            }

            if (!conn.expr) {
                continue;
            }

            bool is_iface_port = false;
            if (formal_p) {
                if (formal_p->is_interface || formal_p->direction == "interface") {
                    is_iface_port = true;
                } else if (!formal_p->type_name.empty()) {
                    std::string base_type = formal_p->type_name;
                    auto dot_pos = base_type.find('.');
                    if (dot_pos != std::string::npos) {
                        base_type = base_type.substr(0, dot_pos);
                    }
                    if (module_defs.count(base_type) && module_defs.at(base_type)->is_interface) {
                        is_iface_port = true;
                    }
                } else if (!formal_p->interface_type_name.empty()) {
                    is_iface_port = true;
                }
            }
            if (!is_iface_port && conn.expr) {
                if (auto mem = dynamic_cast<MemberAccessNode*>(conn.expr.get())) {
                    std::string pkey = scope.empty() ? mem->var_name : (scope + "." + mem->var_name);
                    std::string net_key = scope.empty() ? (mem->var_name + "." + mem->member_name) : (scope + "." + mem->var_name + "." + mem->member_name);
                    bool is_signal_net = (result.net_map.find(net_key) != result.net_map.end());
                    bool formal_is_signal = formal_p && (formal_p->direction == "input" || formal_p->direction == "output" || formal_p->direction == "inout");
                    if (!is_signal_net && !formal_is_signal && (result.interface_instances.count(pkey) || result.interface_port_map.count(pkey))) {
                        is_iface_port = true;
                    }
                }
            }

            if (is_iface_port) {
                std::string actual_iface_name = "";
                std::string modport_view = "";
                if (auto id = dynamic_cast<IdentifierNode*>(conn.expr.get())) {
                    actual_iface_name = id->name;
                } else if (auto mem = dynamic_cast<MemberAccessNode*>(conn.expr.get())) {
                    actual_iface_name = mem->var_name;
                    if (mem->index_expr) {
                        try { actual_iface_name += "[" + std::to_string(eval_const_expr(mem->index_expr.get(), scope)) + "]"; } catch (...) {}
                    }
                    modport_view = mem->member_name;
                } else if (auto idx = dynamic_cast<IndexSelectNode*>(conn.expr.get())) {
                    actual_iface_name = idx->name;
                    if (idx->msb_expr) {
                        try { actual_iface_name += "[" + std::to_string(eval_const_expr(idx->msb_expr.get(), scope)) + "]"; } catch (...) {}
                    }
                }

                if (modport_view.empty() && formal_p && !formal_p->modport_name.empty()) {
                    modport_view = formal_p->modport_name;
                }

                std::string parent_port_key = scope.empty() ? actual_iface_name : (scope + "." + actual_iface_name);
                std::string bound_target = "";
                if (result.interface_port_map.find(parent_port_key) != result.interface_port_map.end()) {
                    bound_target = result.interface_port_map.at(parent_port_key);
                } else if (result.interface_instances.find(parent_port_key) != result.interface_instances.end()) {
                    bound_target = parent_port_key;
                } else {
                    bound_target = parent_port_key;
                }

                std::string child_port_key = child_scope + "." + target_port_name;
                result.interface_port_map[child_port_key] = bound_target;
                if (!modport_view.empty()) {
                    result.modport_binding_map[child_port_key] = modport_view;
                    std::string iface_type = formal_p ? formal_p->interface_name : "";
                    if (iface_type.empty() && current_module_defs) {
                        for (const auto& kv : *current_module_defs) {
                            if (kv.second && kv.second->is_interface && kv.second->modport_map.count(modport_view)) {
                                iface_type = kv.first;
                                break;
                            }
                        }
                    }
                    if (!iface_type.empty() && current_module_defs && current_module_defs->count(iface_type)) {
                        ModuleNode* iface_def = current_module_defs->at(iface_type);
                        if (iface_def && iface_def->modport_map.count(modport_view)) {
                            ModportItemNode* mp = iface_def->modport_map.at(modport_view);
                            for (const auto& kv : mp->port_expr_map) {
                                result.interface_port_map[child_port_key + "." + kv.first] = bound_target + "." + kv.second;
                            }
                        }
                    }
                }
                if (debug_out) {
                    *debug_out << "     * Bound interface port: " << child_port_key 
                               << " -> " << bound_target;
                    if (!modport_view.empty()) {
                        *debug_out << " (modport: " << modport_view << ")";
                    }
                    *debug_out << "\n";
                }
                continue;
            }

            std::string dir = formal_p ? formal_p->direction : "input";
            if (formal_p && formal_p->is_array) {
                std::string child_mem_key = child_scope + "." + target_port_name;
                std::string parent_mem_key = "";
                if (auto pid = dynamic_cast<IdentifierNode*>(conn.expr.get())) {
                    std::string cur_s = scope;
                    while (!cur_s.empty()) {
                        std::string cand = cur_s + "." + pid->name;
                        if (result.memory_map.find(cand) != result.memory_map.end()) {
                            parent_mem_key = cand;
                            break;
                        }
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (parent_mem_key.empty()) {
                        parent_mem_key = scope.empty() ? pid->name : (scope + "." + pid->name);
                    }
                }
                if (dir == "inout") {
                    result.memory_bindings.push_back({parent_mem_key, child_mem_key});
                    result.memory_bindings.push_back({child_mem_key, parent_mem_key});
                } else if (dir == "input") {
                    result.memory_bindings.push_back({parent_mem_key, child_mem_key});
                } else {
                    result.memory_bindings.push_back({child_mem_key, parent_mem_key});
                }
                continue;
            }

            bool is_mem_target = false;
            std::string target_mem_name = "";
            if (auto idx = dynamic_cast<IndexSelectNode*>(conn.expr.get())) {
                std::string cur_s = scope;
                while (!cur_s.empty()) {
                    std::string cand = cur_s + "." + idx->name;
                    if (result.memory_map.find(cand) != result.memory_map.end()) {
                        is_mem_target = true;
                        target_mem_name = cand;
                        break;
                    }
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                }
                if (!is_mem_target && result.memory_map.find(idx->name) != result.memory_map.end()) {
                    is_mem_target = true;
                    target_mem_name = idx->name;
                }
            }
            if (is_mem_target) {
                auto idx = dynamic_cast<IndexSelectNode*>(conn.expr.get());
                size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                if (dir == "input") {
                    auto new_ca = std::make_unique<ContinuousAssignNode>(target_port_name, conn.expr->clone());
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, {child_net_id, 0, result.netlist[child_net_id].width}, rhs_ptr});
                } else if (dir == "output") {
                    uint32_t bit_off = 0, bit_w = 0;
                    if (idx && idx->has_bit_select && idx->bit_msb_expr) {
                        try {
                            uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), scope);
                            uint64_t b_lsb = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : b_msb;
                            if (idx->is_plus_colon) {
                                bit_off = (uint32_t)b_msb;
                                bit_w = (uint32_t)b_lsb;
                            } else if (idx->is_minus_colon) {
                                bit_off = (uint32_t)(b_msb - b_lsb + 1);
                                bit_w = (uint32_t)b_lsb;
                            } else {
                                bit_off = (uint32_t)std::min(b_msb, b_lsb);
                                bit_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            }
                        } catch (...) {}
                    }
                    result.memory_continuous_assigns.push_back({scope, target_mem_name, idx->msb_expr->clone(), std::make_unique<IdentifierNode>(child_scope + "." + target_port_name), "", bit_off, bit_w});
                }
                continue;
            }

            if (dir == "input") {
                if (auto cat = dynamic_cast<ConcatNode*>(conn.expr.get())) {
                    bool all_slices = true;
                    std::vector<NetSliceRef> el_refs;
                    for (auto& el : cat->elements) {
                        try {
                            el_refs.push_back(resolve_slice_ref(el.get(), scope));
                        } catch (...) {
                            all_slices = false;
                            break;
                        }
                    }
                    if (all_slices) {
                        size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                        uint32_t total_w = result.netlist[child_net_id].width;
                        uint32_t cur_offset = total_w;
                        for (const auto& el_ref : el_refs) {
                            if (cur_offset >= el_ref.width) {
                                cur_offset -= el_ref.width;
                            } else {
                                cur_offset = 0;
                            }
                            NetSliceRef child_slice = {child_net_id, cur_offset, el_ref.width};
                            result.slice_bindings.push_back({el_ref, child_slice});
                        }
                        continue;
                    }
                }
                try {
                    NetSliceRef parent_ref = resolve_slice_ref(conn.expr.get(), scope);
                    size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                    NetSliceRef child_ref = {child_net_id, 0, result.netlist[child_net_id].width};
                    if (inst->is_array_instance && inst->array_count > 1 && parent_ref.width == inst->array_count * child_ref.width) {
                        parent_ref.offset += (uint32_t)(inst->array_index * child_ref.width);
                        parent_ref.width = child_ref.width;
                    }
                    result.slice_bindings.push_back({parent_ref, child_ref});
                } catch (...) {
                    size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                    auto new_ca = std::make_unique<ContinuousAssignNode>(target_port_name, conn.expr->clone());
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, {child_net_id, 0, result.netlist[child_net_id].width}, rhs_ptr});
                    try {
                        LogicVal init_val = eval_const_logic_val(conn.expr.get(), scope);
                        if (init_val.width != result.netlist[child_net_id].width) {
                            init_val = LogicOps::cast_width(init_val, result.netlist[child_net_id].width, result.netlist[child_net_id].is_signed);
                        }
                        result.netlist[child_net_id].set(init_val);
                    } catch (...) {}
                }
            } else {
                if (dir != "inout") {
                    if (auto cat = dynamic_cast<ConcatNode*>(conn.expr.get())) {
                        size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                        uint32_t total_w = result.netlist[child_net_id].width;
                        uint32_t cur_offset = total_w;
                        for (auto& el : cat->elements) {
                            NetSliceRef el_ref = resolve_slice_ref(el.get(), scope);
                            if (cur_offset >= el_ref.width) {
                                cur_offset -= el_ref.width;
                            } else {
                                cur_offset = 0;
                            }
                            NetSliceRef child_slice = {child_net_id, cur_offset, el_ref.width};
                            result.slice_bindings.push_back({child_slice, el_ref});
                        }
                        continue;
                    }
                }
                NetSliceRef parent_ref = resolve_slice_ref(conn.expr.get(), scope);
                size_t child_net_id = result.net_map.at(child_scope + "." + target_port_name);
                NetSliceRef child_ref = {child_net_id, 0, result.netlist[child_net_id].width};
                if (inst->is_array_instance && inst->array_count > 1 && parent_ref.width == inst->array_count * child_ref.width) {
                    parent_ref.offset += (uint32_t)(inst->array_index * child_ref.width);
                    parent_ref.width = child_ref.width;
                }

                if (dir == "inout") {
                    if (result.netlist[parent_ref.net_id].kind == NetKind::VAR) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: variable connected to inout port per IEEE 1800-2023 section 23.3.3.1");
                    }
                    if (parent_ref.width != child_ref.width) {
                        throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: bit width mismatch on inout port per IEEE 1800-2023 section 23.3.3.1");
                    }
                    alias_pairs.push_back(NetAliasPair(parent_ref.net_id, child_net_id, "", 0));
                } else {
                    result.slice_bindings.push_back({child_ref, parent_ref});
                }
            }
        }
}

