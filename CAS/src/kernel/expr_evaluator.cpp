#include "expr_eval_internal.hpp"

ExprEvaluator::ExprEvaluator(Engine& eng) : engine(eng) {}

LogicVal ExprEvaluator::eval(ExpressionNode* expr, const std::string& scope) {
    if (!expr) return LogicVal::make_x(1);
    switch (expr->expr_kind) {
        case ExprKind::NUMBER:
            return eval_number(static_cast<NumberNode*>(expr), scope);
        case ExprKind::IDENTIFIER:
            return eval_identifier(static_cast<IdentifierNode*>(expr), scope);
        case ExprKind::BINARY_OP:
            return eval_binary_op_node(static_cast<BinaryOpNode*>(expr), scope);
        case ExprKind::CONCAT:
            return eval_concat(static_cast<ConcatNode*>(expr), scope);
        case ExprKind::REPLICATE:
            return eval_replicate(static_cast<ReplicateNode*>(expr), scope);
        case ExprKind::INDEX_SELECT:
            return eval_index_select(static_cast<IndexSelectNode*>(expr), scope);
        default:
            break;
    }

    if (auto tue = dynamic_cast<TaggedUnionExprNode*>(expr)) {
        LogicVal payload(1, 0, 0);
        if (tue->payload_expr) {
            payload = eval(tue->payload_expr.get(), scope);
        } else {
            payload = LogicVal(0, 0, 0);
        }
        LogicVal res = payload;
        res.is_tagged_union = true;
        res.tag_member = tue->member_name;
        return res;
    }

    if (auto incdec = dynamic_cast<IncDecExprNode*>(expr)) {
        LogicVal cur_val = eval(incdec->operand.get(), scope);
        LogicVal one = cur_val.is_real ? LogicVal::make_real(1.0) : LogicVal::make_known(cur_val.width, 1, cur_val.is_signed);
        LogicVal new_val = (incdec->op == "++")
            ? eval_binary_op("+", cur_val, one)
            : eval_binary_op("-", cur_val, one);
        writeback_lvalue(incdec->operand.get(), new_val, scope);
        return incdec->is_prefix ? new_val : cur_val;
    }

    if (auto assign_node = dynamic_cast<AssignExprNode*>(expr)) {
        LogicVal rhs_val = eval(assign_node->rhs.get(), scope);
        LogicVal val_to_store = rhs_val;
        if (assign_node->op != "=") {
            LogicVal lhs_val = eval(assign_node->lhs.get(), scope);
            std::string base_op = assign_node->op;
            if (!base_op.empty() && base_op.back() == '=') {
                base_op.pop_back();
            }
            val_to_store = eval_binary_op(base_op, lhs_val, rhs_val);
        }
        return writeback_lvalue(assign_node->lhs.get(), val_to_store, scope);
    }

    if (dynamic_cast<NullNode*>(expr)) {
        return LogicVal(64, 0, 0);
    }

    if (dynamic_cast<ThisNode*>(expr)) {
        if (current_this) return LogicVal(64, current_this->handle_id, 0);
        return LogicVal(64, 0, 0);
    }

    if (auto sbin = dynamic_cast<SequenceBinaryOpNode*>(expr)) {
        LogicVal l = eval(sbin->lhs.get(), scope);
        LogicVal r = eval(sbin->rhs.get(), scope);
        bool l_true = (!l.is_unknown() && l.is_true());
        bool r_true = (!r.is_unknown() && r.is_true());
        switch (sbin->op) {
            case SequenceBinaryOp::AND:
            case SequenceBinaryOp::INTERSECT:
            case SequenceBinaryOp::THROUGHOUT:
            case SequenceBinaryOp::WITHIN:
                return LogicVal(1, (l_true && r_true) ? 1 : 0, 0);
            case SequenceBinaryOp::OR:
                return LogicVal(1, (l_true || r_true) ? 1 : 0, 0);
        }
    }

    if (auto sconcat = dynamic_cast<SequenceConcatNode*>(expr)) {
        bool all_true = true;
        for (const auto& elem : sconcat->elements) {
            if (elem.expr) {
                LogicVal v = eval(elem.expr.get(), scope);
                if (v.is_unknown() || !v.is_true()) {
                    all_true = false;
                    break;
                }
            }
        }
        return LogicVal(1, all_true ? 1 : 0, 0);
    }

    if (auto sfn = dynamic_cast<SysSampledFuncNode*>(expr)) {
        return eval_sampled_func(sfn, scope);
    }

    if (auto tnn = dynamic_cast<TypeNameNode*>(expr)) {
        return eval_typename(tnn, scope);
    }

    if (auto ton = dynamic_cast<TypeOpNode*>(expr)) {
        return eval_typeop(ton, scope);
    }

    if (auto vin = dynamic_cast<VectorIntrinsicNode*>(expr)) {
        return eval_vector_intrinsic(vin, scope);
    }
    if (auto clog = dynamic_cast<Clog2Node*>(expr)) {
        return eval_clog2(clog, scope);
    }
    if (auto cbn = dynamic_cast<CountBitsNode*>(expr)) {
        return eval_countbits(cbn, scope);
    }
    if (auto adqn = dynamic_cast<ArrayDimensionQueryNode*>(expr)) {
        return eval_array_dimension_query(adqn, scope);
    }
    if (auto abqn = dynamic_cast<ArrayBoundQueryNode*>(expr)) {
        return eval_array_bound_query(abqn, scope);
    }
    if (auto sfn = dynamic_cast<SFormatfNode*>(expr)) {
        return eval_sformatf(sfn, scope);
    }


    if (auto aqn = dynamic_cast<ArrayQueryNode*>(expr)) {
        std::string var_name = "";
        bool is_index_select = false;
        if (auto id = dynamic_cast<IdentifierNode*>(aqn->array_expr.get())) {
            var_name = id->name;
        } else if (auto ma = dynamic_cast<MemberAccessNode*>(aqn->array_expr.get())) {
            var_name = ma->var_name + "." + ma->member_name;
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(aqn->array_expr.get())) {
            var_name = idx->name;
            is_index_select = true;
        }

        VariableDimMetadata meta;
        bool found = false;

        // Check local variables in execution context
        if (!var_name.empty() && context.has_active_frame()) {
            LocalVar* loc = context.lookup_local(var_name);
            if (loc) {
                if (loc->is_dynamic_array) {
                    meta.is_dynamic = true;
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 1;
                    int64_t n = (int64_t)loc->dyn_array_data.size();
                    int64_t r = (n > 0) ? (n - 1) : -1;
                    meta.dimensions.push_back({0, r, true, true, false});
                    if (loc->dyn_array_data.elem_width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->dyn_array_data.elem_width - 1, 0, false, false, false});
                    }
                    found = true;
                } else if (loc->is_queue) {
                    meta.is_queue = true;
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 1;
                    int64_t n = (int64_t)loc->queue_data.size();
                    int64_t r = (n > 0) ? (n - 1) : -1;
                    meta.dimensions.push_back({0, r, true, false, true});
                    if (loc->queue_data.elem_width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->queue_data.elem_width - 1, 0, false, false, false});
                    }
                    found = true;
                } else if (!loc->dimensions.empty()) {
                    meta.dimensions = loc->dimensions;
                    meta.unpacked_dims = loc->unpacked_dims;
                    meta.is_vector_or_array = true;
                    found = true;
                } else if (loc->value.is_string || loc->type_name == "string") {
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 0;
                    int64_t n = (int64_t)loc->value.str_val.size();
                    int64_t r = (n > 0) ? (n - 1) : 0;
                    meta.dimensions.push_back({0, r, false, false, false});
                    found = true;
                } else if (loc->width > 1) {
                    meta.dimensions.push_back({(int64_t)loc->width - 1, 0, false, false, false});
                    meta.unpacked_dims = 0;
                    meta.is_vector_or_array = true;
                    found = true;
                }
            }
        }

        // Check call stack
        if (!found && !var_name.empty() && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* loc = it->local_frame.get_var(var_name);
                if (loc) {
                    if (loc->is_dynamic_array) {
                        meta.is_dynamic = true;
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 1;
                        int64_t n = (int64_t)loc->dyn_array_data.size();
                        int64_t r = (n > 0) ? (n - 1) : -1;
                        meta.dimensions.push_back({0, r, true, true, false});
                        if (loc->dyn_array_data.elem_width > 1) {
                            meta.dimensions.push_back({(int64_t)loc->dyn_array_data.elem_width - 1, 0, false, false, false});
                        }
                        found = true;
                        break;
                    } else if (loc->is_queue) {
                        meta.is_queue = true;
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 1;
                        int64_t n = (int64_t)loc->queue_data.size();
                        int64_t r = (n > 0) ? (n - 1) : -1;
                        meta.dimensions.push_back({0, r, true, false, true});
                        if (loc->queue_data.elem_width > 1) {
                            meta.dimensions.push_back({(int64_t)loc->queue_data.elem_width - 1, 0, false, false, false});
                        }
                        found = true;
                        break;
                    } else if (!loc->dimensions.empty()) {
                        meta.dimensions = loc->dimensions;
                        meta.unpacked_dims = loc->unpacked_dims;
                        meta.is_vector_or_array = true;
                        found = true;
                        break;
                    } else if (loc->value.is_string || loc->type_name == "string") {
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 0;
                        int64_t n = (int64_t)loc->value.str_val.size();
                        int64_t r = (n > 0) ? (n - 1) : 0;
                        meta.dimensions.push_back({0, r, false, false, false});
                        found = true;
                        break;
                    } else if (loc->width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->width - 1, 0, false, false, false});
                        meta.unpacked_dims = 0;
                        meta.is_vector_or_array = true;
                        found = true;
                        break;
                    }
                }
            }
        }

        // Check engine dynamic array
        if (!found && !var_name.empty()) {
            DynamicArrayObject* da = engine.get_dynamic_array(var_name, scope);
            if (da) {
                meta.is_dynamic = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)da->size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, true, false});
                if (da->elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)da->elem_width - 1, 0, false, false, false});
                }
                found = true;
            }
        }

        // Check engine queue
        if (!found && !var_name.empty()) {
            QueueObject* q = engine.get_queue(var_name, scope);
            if (q) {
                meta.is_queue = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)q->size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, false, true});
                if (q->elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)q->elem_width - 1, 0, false, false, false});
                }
                found = true;
            }
        }

        // Check engine memory_map (unpacked array)
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            std::string mem_key = "";
            if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
            else if (engine.memory_map.find(var_name) != engine.memory_map.end()) mem_key = var_name;
            if (!mem_key.empty()) {
                const auto& mem = engine.memory_map.at(mem_key);
                meta.dimensions = mem.dimensions;
                meta.unpacked_dims = mem.unpacked_dims_count;
                meta.is_vector_or_array = true;
                found = true;
            }
        }

        // Check engine.var_dimensions
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
                meta = engine.var_dimensions.at(scoped_var);
                found = true;
            } else if (engine.var_dimensions.find(var_name) != engine.var_dimensions.end()) {
                meta = engine.var_dimensions.at(var_name);
                found = true;
            }
        }

        // Check engine.net_map
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            size_t nid = (size_t)-1;
            if (engine.net_map.find(scoped_var) != engine.net_map.end()) nid = engine.net_map.at(scoped_var);
            else if (engine.net_map.find(var_name) != engine.net_map.end()) nid = engine.net_map.at(var_name);
            if (nid != (size_t)-1) {
                const auto& net = engine.netlist[nid];
                if (net.width > 1) {
                    meta.dimensions.push_back({(int64_t)net.width - 1, 0, false, false, false});
                    meta.unpacked_dims = 0;
                    meta.is_vector_or_array = true;
                    found = true;
                }
            }
        }

        // Check Parser::find_type_dim_metadata
        if (!found && !var_name.empty()) {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                meta = *tmeta;
                found = true;
            }
        }

        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            LogicVal pval;
            bool has_pval = false;
            if (engine.param_val_map.count(scoped_var)) {
                pval = engine.param_val_map.at(scoped_var);
                has_pval = true;
            } else if (engine.param_val_map.count(var_name)) {
                pval = engine.param_val_map.at(var_name);
                has_pval = true;
            } else if (engine.param_map.count(scoped_var)) {
                pval = LogicVal::make_known(32, engine.param_map.at(scoped_var));
                has_pval = true;
            } else if (engine.param_map.count(var_name)) {
                pval = LogicVal::make_known(32, engine.param_map.at(var_name));
                has_pval = true;
            }
            if (has_pval) {
                uint32_t w = pval.width > 0 ? pval.width : 32;
                meta.dimensions.push_back({(int64_t)w - 1, 0, false, false, false});
                meta.unpacked_dims = 0;
                meta.is_vector_or_array = true;
                found = true;
            }
        }

        if (found && is_index_select && !meta.dimensions.empty()) {
            meta.dimensions.erase(meta.dimensions.begin());
            if (meta.unpacked_dims > 0) meta.unpacked_dims--;
        }

        // Diagnostic enforcement: non-array / non-vector variables
        if (!found || !meta.is_vector_or_array || meta.dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
        }

        if (aqn->query_type == ArrayQueryType::DIMENSIONS) {
            return LogicVal::make_known(32, meta.dimensions.size(), true);
        }
        if (aqn->query_type == ArrayQueryType::UNPACKED_DIMENSIONS) {
            return LogicVal::make_known(32, meta.unpacked_dims, true);
        }

        int64_t dim = 1;
        if (aqn->dim_expr) {
            LogicVal dval = eval(aqn->dim_expr.get(), scope);
            dim = (int64_t)dval.aval;
        }

        // Diagnostic enforcement: invalid dimension index
        if (dim < 1 || (size_t)dim > meta.dimensions.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 7.11");
        }

        const auto& d = meta.dimensions[dim - 1];
        switch (aqn->query_type) {
            case ArrayQueryType::SIZE:
                return LogicVal::make_known(32, (uint64_t)d.size(), true);
            case ArrayQueryType::LEFT:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.left, true);
            case ArrayQueryType::RIGHT:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.right, true);
            case ArrayQueryType::LOW:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.low(), true);
            case ArrayQueryType::HIGH:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.high(), true);
            case ArrayQueryType::INCREMENT: {
                int64_t inc = d.increment();
                uint64_t val = (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
                LogicVal res = LogicVal::make_known(32, val, true);
                return res;
            }
            default:
                break;
        }
        return LogicVal::make_x(32);
    }

    if (auto rep = dynamic_cast<SequenceRepetitionNode*>(expr)) {
        return eval(rep->expr.get(), scope);
    }

    if (auto scat = dynamic_cast<SequenceConcatNode*>(expr)) {
        for (const auto& item : scat->elements) {
            if (item.expr) {
                LogicVal v = eval(item.expr.get(), scope);
                if (v.is_unknown() || !v.is_true()) return LogicVal::make_known(1, 0);
            }
        }
        return LogicVal::make_known(1, 1);
    }

    if (auto match_node = dynamic_cast<SequenceMatchItemNode*>(expr)) {
        if (!current_sva_local_vars) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sequence match item used outside sequence/property context per IEEE 1800-2023 section 16.10 & 16.11");
        }
        LogicVal val = eval(match_node->expr.get(), scope);
        if (!val.is_unknown() && val.is_true()) {
            for (const auto& a : match_node->match_assignments) {
                if (!a.is_subroutine) {
                    LogicVal rval = eval(a.expr.get(), scope);
                    auto it = current_sva_local_vars->find(a.var_name);
                    if (it != current_sva_local_vars->end() && it->second.width > 0) {
                        uint32_t target_w = it->second.width;
                        if (rval.width != target_w) {
                            rval = LogicVal(target_w, rval.aval, rval.bval);
                        }
                    }
                    (*current_sva_local_vars)[a.var_name] = rval;
                } else {
                    if (pending_subroutines) {
                        std::vector<LogicVal> evaluated_args;
                        if (auto fn = dynamic_cast<FunctionCallNode*>(a.expr.get())) {
                            for (const auto& arg : fn->args) {
                                evaluated_args.push_back(eval(arg.get(), scope));
                            }
                        }
                        pending_subroutines->push_back({a.var_name, evaluated_args, scope});
                    }
                }
            }
        }
        return val;
    }

    if (auto cast_call = dynamic_cast<SysCastCallNode*>(expr)) {
        if (!cast_call->dest_expr) {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a singular variable lvalue per IEEE 1800-2023 section 6.24.2");
        }

        std::string dest_name;
        std::string obj_name;
        bool is_member = false;
        bool is_index = false;

        if (auto id = dynamic_cast<IdentifierNode*>(cast_call->dest_expr.get())) {
            dest_name = id->name;
        } else if (auto mem = dynamic_cast<MemberAccessNode*>(cast_call->dest_expr.get())) {
            dest_name = mem->member_name;
            obj_name = mem->var_name;
            is_member = true;
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(cast_call->dest_expr.get())) {
            dest_name = idx->name;
            is_index = true;
        } else {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a singular variable lvalue per IEEE 1800-2023 section 6.24.2");
        }

        // Check if destination is a parameter or constant
        std::string param_key = scope.empty() ? dest_name : (scope + "." + dest_name);
        if (engine.param_map.count(param_key) || engine.param_map.count(dest_name)) {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a variable, not a constant/parameter per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
        }

        // Check if destination is a Net (wire, wand, wor, tri) rather than a variable
        size_t dest_nid = engine.get_net_id(scope, dest_name);
        if (dest_nid != (size_t)-1 && !is_member && !is_index) {
            if (engine.netlist[dest_nid].kind != NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a variable, not a net per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
            }
        }

        LocalVar* dest_local = nullptr;
        if (!is_member) {
            if (context.has_active_frame()) {
                dest_local = context.lookup_local(dest_name);
            }
            if (!dest_local && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    dest_local = it->local_frame.get_var(dest_name);
                    if (dest_local) break;
                }
            }
        }

        // 1. Check if destination is a Class Handle
        bool is_class_dest = false;
        std::string dest_class_type;
        if (dest_local) {
            if (dest_local->is_class_handle || engine.is_class(dest_local->class_type_name) || engine.is_class(dest_local->type_name)) {
                is_class_dest = true;
                dest_class_type = !dest_local->class_type_name.empty() ? dest_local->class_type_name : dest_local->type_name;
            }
        } else if (dest_nid != (size_t)-1) {
            if (engine.netlist[dest_nid].is_class_handle || engine.is_class(engine.netlist[dest_nid].type_name)) {
                is_class_dest = true;
                dest_class_type = !engine.netlist[dest_nid].type_name.empty() ? engine.netlist[dest_nid].type_name : engine.get_class_type(dest_name, scope);
            }
        } else if (current_this && current_this->has_property(dest_name)) {
            if (current_this->class_def) {
                auto mv = current_this->class_def->find_member_var(dest_name);
                if (mv && (mv->is_class_handle || engine.is_class(mv->class_type_name))) {
                    is_class_dest = true;
                    dest_class_type = mv->class_type_name;
                }
            }
        }

        if (is_class_dest) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                if (dest_local) dest_local->value = LogicVal(64, 0, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, 0, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, 0, 0));
                return LogicVal::make_known(32, 1);
            }

            // Incompatible type validation
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && !sloc->is_class_handle && !engine.is_class(sloc->type_name) && sloc->type_name != "chandle") {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && !engine.netlist[snid].is_class_handle && !engine.is_class(engine.netlist[snid].type_name)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2");
            }

            uint64_t src_handle = src_val.aval;
            if (src_handle == 0) {
                if (dest_local) dest_local->value = LogicVal(64, 0, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, 0, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, 0, 0));
                return LogicVal::make_known(32, 1);
            }

            auto src_obj = engine.get_class_object(src_handle);
            if (!src_obj) {
                return LogicVal::make_known(32, 0);
            }

            if (src_obj->is_instance_of(dest_class_type)) {
                if (dest_local) dest_local->value = LogicVal(64, src_handle, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, src_handle, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, src_handle, 0));
                return LogicVal::make_known(32, 1);
            } else {
                return LogicVal::make_known(32, 0);
            }
        }

        // 2. Check if destination is an Enum variable
        const EnumType* dest_enum_type = nullptr;
        std::string dest_tname = dest_local ? dest_local->type_name : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].type_name : "");
        if (!dest_tname.empty()) {
            std::string scoped_et = scope.empty() ? dest_tname : (scope + "." + dest_tname);
            if (engine.enum_types.find(scoped_et) != engine.enum_types.end()) {
                dest_enum_type = &engine.enum_types.at(scoped_et);
            } else if (engine.enum_types.find(dest_tname) != engine.enum_types.end()) {
                dest_enum_type = &engine.enum_types.at(dest_tname);
            } else {
                for (const auto& pkg_pair : engine.package_defs) {
                    std::string qname = pkg_pair.first + "::" + dest_tname;
                    if (engine.enum_types.find(qname) != engine.enum_types.end()) {
                        dest_enum_type = &engine.enum_types.at(qname);
                        break;
                    }
                }
            }
        }
        if (!dest_enum_type) {
            std::string scoped_var = scope.empty() ? dest_name : (scope + "." + dest_name);
            if (engine.var_to_enum_type.find(scoped_var) != engine.var_to_enum_type.end()) {
                std::string et_name = engine.var_to_enum_type.at(scoped_var);
                if (engine.enum_types.find(et_name) != engine.enum_types.end()) {
                    dest_enum_type = &engine.enum_types.at(et_name);
                }
            } else if (engine.var_to_enum_type.find(dest_name) != engine.var_to_enum_type.end()) {
                std::string et_name = engine.var_to_enum_type.at(dest_name);
                if (engine.enum_types.find(et_name) != engine.enum_types.end()) {
                    dest_enum_type = &engine.enum_types.at(et_name);
                }
            }
        }

        if (dest_enum_type) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2");
            }
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && (sloc->is_class_handle || sloc->is_chandle || sloc->is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.netlist[snid].is_chandle || engine.netlist[snid].is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2");
            }

            bool match_found = false;
            LogicVal matched_val;
            uint32_t ew = dest_enum_type->width;
            uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);

            bool out_of_width = false;
            if (!dest_enum_type->is_signed && src_val.width > ew) {
                if ((src_val.aval & ~mask) != 0 || (src_val.bval & ~mask) != 0) {
                    out_of_width = true;
                }
            }

            if (!out_of_width) {
                uint64_t masked_a = src_val.aval & mask;
                uint64_t masked_b = src_val.bval & mask;
                for (const auto& m : dest_enum_type->members) {
                    uint64_t m_mask = (m.val.width >= 64) ? ~0ULL : ((1ULL << m.val.width) - 1);
                    if ((m.val.aval & m_mask) == masked_a && (m.val.bval & m_mask) == masked_b) {
                        match_found = true;
                        matched_val = LogicVal(ew, masked_a, masked_b, dest_enum_type->is_signed);
                        break;
                    }
                }
            }

            if (match_found) {
                if (dest_local) dest_local->value = matched_val;
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(matched_val);
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, matched_val);
                return LogicVal::make_known(32, 1);
            } else {
                return LogicVal::make_known(32, 0);
            }
        }

        // 3. Singular Integral Destination
        if (dest_local || dest_nid != (size_t)-1 || (current_this && current_this->has_property(dest_name))) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2");
            }
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && (sloc->is_class_handle || sloc->is_chandle || sloc->is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.netlist[snid].is_chandle || engine.netlist[snid].is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2");
            }

            uint32_t dest_w = dest_local ? dest_local->width : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].width : 32);
            bool dest_s = dest_local ? dest_local->is_signed : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].is_signed : false);
            LogicVal casted = LogicOps::cast_width(src_val, dest_w, dest_s);
            if (dest_local) dest_local->value = casted;
            else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(casted);
            else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, casted);
            return LogicVal::make_known(32, 1);
        }

        throw std::runtime_error("[CAS-DTINPCIL] Undefined destination variable in $cast per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
    }

    if (auto cnew = dynamic_cast<ClassNewNode*>(expr)) {
        if (cnew->class_type_name == "semaphore") {
            int keys = 0;
            if (!cnew->args.empty()) {
                LogicVal kval = eval(cnew->args[0].get(), scope);
                keys = kval.is_unknown() ? 0 : (int)kval.aval;
            }
            auto sobj = engine.allocate_semaphore(keys);
            return LogicVal(64, sobj->handle_id, 0);
        }
        if (cnew->class_type_name == "mailbox") {
            int bound = 0;
            if (!cnew->args.empty()) {
                LogicVal bval = eval(cnew->args[0].get(), scope);
                bound = bval.is_unknown() ? 0 : (int)bval.aval;
            }
            auto mobj = engine.allocate_mailbox(bound);
            return LogicVal(64, mobj->handle_id, 0);
        }
        if (!cnew->class_type_name.empty()) {
            auto obj = engine.allocate_class_object(cnew->class_type_name);
            bool is_shallow_copy = false;
            if (cnew->is_shallow_copy && cnew->args.size() == 1 && cnew->arg_names.empty()) {
                LogicVal arg_v = eval(cnew->args[0].get(), scope);
                if (arg_v.aval == 0) {
                    throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: shallow copy of null class handle per IEEE 1800-2023 section 8.7");
                }
                auto src_obj = engine.get_class_object(arg_v.aval);
                if (src_obj) {
                    obj->properties = src_obj->properties;
                    obj->dynamic_arrays = src_obj->dynamic_arrays;
                    obj->virtual_interfaces = src_obj->virtual_interfaces;
                    is_shallow_copy = true;
                }
            }
            if (!is_shallow_copy) {
                FunctionNode* ctor = obj->class_def ? obj->class_def->get_constructor() : nullptr;
                if (ctor) {
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : cnew->args) arg_vals.push_back(eval(a.get(), scope));
                    LogicVal dummy;
                    eval_class_method(obj.get(), ctor, arg_vals, dummy);
                }
            }
            return LogicVal(64, obj->handle_id, 0);
        }
        return LogicVal(64, 0, 0);
    }

    if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
        if (smc->method_name == "create") {
            std::string target_cls = smc->class_type_name;
            auto pos = target_cls.rfind("::type_id");
            if (pos != std::string::npos) {
                target_cls = target_cls.substr(0, pos);
            }
            if (!target_cls.empty()) {
                auto obj = engine.allocate_class_object(target_cls);
                FunctionNode* ctor = obj->class_def ? obj->class_def->get_constructor() : nullptr;
                if (ctor) {
                    std::vector<LogicVal> arg_vals;
                    for (auto& a : smc->args) arg_vals.push_back(eval(a.get(), scope));
                    LogicVal dummy;
                    eval_class_method(obj.get(), ctor, arg_vals, dummy);
                }
                return LogicVal(64, obj->handle_id, 0);
            }
        }

        std::string full_fn = smc->class_type_name + "::" + smc->method_name;
        if (engine.function_map.find(full_fn) != engine.function_map.end() ||
            engine.function_map.find(smc->method_name) != engine.function_map.end()) {
            std::vector<LogicVal> evaluated_args;
            for (auto& a : smc->args) evaluated_args.push_back(eval(a.get(), scope));
            LogicVal ret(32, 0, 0);
            if (eval_function(full_fn, evaluated_args, ret)) return ret;
            if (eval_function(smc->method_name, evaluated_args, ret)) return ret;
        }

        const ClassNode* cls_def = engine.get_class_def(smc->class_type_name);
        if (cls_def) {
            FunctionNode* fn = cls_def->get_function(smc->method_name);
            if (fn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : smc->args) arg_vals.push_back(eval(a.get(), scope));
                LogicVal res;
                eval_static_class_method(smc->class_type_name, fn, arg_vals, res, &smc->args, scope);
                return res;
            }
        }
        return LogicVal::make_known(32, 0);
    }

    if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
        std::string full_id = sma->class_type_name + "::" + sma->member_name;
        if (engine.param_val_map.find(full_id) != engine.param_val_map.end()) {
            return engine.param_val_map.at(full_id);
        }
        if (engine.param_map.find(full_id) != engine.param_map.end()) {
            return LogicVal::make_known(32, engine.param_map.at(full_id));
        }
        if (engine.enum_constant_map.find(full_id) != engine.enum_constant_map.end()) {
            return engine.enum_constant_map.at(full_id);
        }
        if (engine.net_map.find(full_id) != engine.net_map.end()) {
            return engine.netlist[engine.net_map.at(full_id)].value;
        }
        if (engine.package_defs.find(sma->class_type_name) != engine.package_defs.end()) {
            const auto& pkg = engine.package_defs.at(sma->class_type_name);
            for (const auto& p : pkg->parameters) {
                if (p.name == sma->member_name) {
                    return eval(p.default_expr.get(), sma->class_type_name);
                }
            }
            if (pkg->param_constants.count(sma->member_name)) {
                return LogicVal::make_known(32, pkg->param_constants.at(sma->member_name));
            }
            if (pkg->enum_constant_map.count(sma->member_name)) {
                return pkg->enum_constant_map.at(sma->member_name);
            }
        }
        return engine.get_class_static_var(sma->class_type_name, sma->member_name);
    }

    if (auto inside_node = dynamic_cast<InsideNode*>(expr)) {
        LogicVal target_val = eval(inside_node->target.get(), scope);
        bool has_unknown = false;
        for (const auto& r : inside_node->ranges) {
            if (r.high) {
                LogicVal lo = eval(r.low.get(), scope);
                LogicVal hi = eval(r.high.get(), scope);
                if (lo.is_string || lo.is_real || hi.is_string || hi.is_real || target_val.is_string || target_val.is_real) {
                    throw std::runtime_error("[CAS-DTINPCIL] Inside operator bounded range bounds must be integral values per IEEE 1800-2023 section 11.4.13");
                }
                if (target_val.is_unknown() || lo.is_unknown() || hi.is_unknown()) {
                    has_unknown = true;
                    continue;
                }
                bool is_signed = target_val.is_signed && lo.is_signed && hi.is_signed;
                if (is_signed) {
                    int64_t t = target_val.to_signed();
                    int64_t l = lo.to_signed();
                    int64_t h = hi.to_signed();
                    if ((l <= t && t <= h) || (h <= t && t <= l)) {
                        return LogicVal::make_known(1, 1);
                    }
                } else {
                    uint64_t t = target_val.aval;
                    uint64_t l = lo.aval;
                    uint64_t h = hi.aval;
                    if ((l <= t && t <= h) || (h <= t && t <= l)) {
                        return LogicVal::make_known(1, 1);
                    }
                }
            } else {
                LogicVal v = eval(r.low.get(), scope);
                LogicVal cmp = LogicOps::wildcard_eq(target_val, v);
                if (cmp.is_unknown()) {
                    has_unknown = true;
                } else if (cmp.aval == 1) {
                    return LogicVal::make_known(1, 1);
                }
            }
        }
        if (has_unknown) {
            return LogicVal::make_x(1);
        }
        return LogicVal::make_known(1, 0);
    }

    if (auto rcall = dynamic_cast<RandomizeCallNode*>(expr)) {
        ClassObject* cl_obj = nullptr;
        if (!rcall->target_handle) {
            cl_obj = current_this;
        } else if (dynamic_cast<ThisNode*>(rcall->target_handle.get())) {
            cl_obj = current_this;
        } else if (auto id = dynamic_cast<IdentifierNode*>(rcall->target_handle.get())) {
            std::string var_name = id->name;
            if (var_name == "this") {
                cl_obj = current_this;
            } else {
                if (context.has_active_frame()) {
                    LocalVar* local = context.lookup_local(var_name);
                    if (local && local->is_class_handle) {
                        cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                }
                if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(var_name);
                        if (local && local->is_class_handle) {
                            cl_obj = engine.get_class_object(local->value.aval).get();
                            break;
                        }
                    }
                }
                if (!cl_obj) {
                    size_t nid = engine.get_net_id(scope, var_name);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                        cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                    }
                }
            }
        }
        if (!cl_obj && rcall->target_handle) {
            LogicVal hval = eval(rcall->target_handle.get(), scope);
            if (!hval.is_unknown() && hval.aval != 0) {
                cl_obj = engine.get_class_object(hval.aval).get();
            }
        }
        if (!cl_obj) {
            return LogicVal::make_known(32, 0);
        }

        ClassObject* prev_this = current_this;
        current_this = cl_obj;
        bool ok = engine.solver.solve(cl_obj, rcall->inline_constraints, scope, [&](ExpressionNode* e) {
            return eval(e, scope);
        });
        current_this = prev_this;
        return LogicVal::make_known(32, ok ? 1 : 0);
    }

    if (auto str_node = dynamic_cast<StringNode*>(expr)) {
        return LogicVal::make_string(str_node->value);
    }

    if (auto num = dynamic_cast<NumberNode*>(expr)) return eval_number(num, scope);

    if (auto new_arr = dynamic_cast<NewArrayNode*>(expr)) {
        return eval(new_arr->size_expr.get(), scope);
    }

    if (auto cast_node = dynamic_cast<CastNode*>(expr)) {
        LogicVal val = eval(cast_node->expr.get(), scope);
        if (cast_node->width > 0) {
            return LogicOps::cast_width(val, cast_node->width, cast_node->is_signed || val.is_signed);
        }
        if (cast_node->target_type == "bit" || cast_node->target_type == "logic") {
            return LogicOps::cast_width(val, 1, false);
        }
        if (cast_node->target_type == "int" || cast_node->target_type == "integer") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(32, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "shortint") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(16, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "byte") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(8, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "longint") {
            if (val.is_real) {
                int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                return LogicVal::make_known(64, static_cast<uint64_t>(r), true);
            }
            LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
            res.is_signed = true;
            return res;
        }
        if (cast_node->target_type == "real" || cast_node->target_type == "shortreal") {
            return LogicVal::make_real(val.to_real());
        }
        std::string scoped_type = scope.empty() ? cast_node->target_type : (scope + "." + cast_node->target_type);
        const EnumType* et = nullptr;
        if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
            et = &engine.enum_types.at(scoped_type);
        } else if (engine.enum_types.find(cast_node->target_type) != engine.enum_types.end()) {
            et = &engine.enum_types.at(cast_node->target_type);
        }
        if (et) {
            return LogicOps::cast_width(val, et->width, et->is_signed);
        }
        const PackedStructType* st = nullptr;
        if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) {
            st = &engine.struct_types.at(scoped_type);
        } else if (engine.struct_types.find(cast_node->target_type) != engine.struct_types.end()) {
            st = &engine.struct_types.at(cast_node->target_type);
        }
        if (st) {
            return LogicOps::cast_width(val, st->total_width, st->is_signed);
        }
        const SimpleTypeInfo* si = nullptr;
        if (engine.simple_types.find(scoped_type) != engine.simple_types.end()) {
            si = &engine.simple_types.at(scoped_type);
        } else if (engine.simple_types.find(cast_node->target_type) != engine.simple_types.end()) {
            si = &engine.simple_types.at(cast_node->target_type);
        }
        if (si) {
            return LogicOps::cast_width(val, si->width, si->is_signed);
        }
        return val;
    }

    if (auto scast = dynamic_cast<StaticCastExprNode*>(expr)) {
        if (scast->kind == CastKind::SIZE) {
            uint32_t width = scast->target_width;
            if (scast->size_expr) {
                LogicVal sv = eval(scast->size_expr.get(), scope);
                if (sv.aval > 0) width = static_cast<uint32_t>(sv.aval);
            }
            if (!scast->target_type_name.empty()) {
                bool found = false;
                std::string cur_scope = scope;
                while (!cur_scope.empty()) {
                    std::string scoped_name = cur_scope + "." + scast->target_type_name;
                    if (engine.param_map.count(scoped_name)) {
                        width = static_cast<uint32_t>(engine.param_map.at(scoped_name));
                        found = true;
                        break;
                    }
                    auto dot = cur_scope.rfind('.');
                    if (dot == std::string::npos) break;
                    cur_scope = cur_scope.substr(0, dot);
                }
                if (!found && engine.param_map.count(scast->target_type_name)) {
                    width = static_cast<uint32_t>(engine.param_map.at(scast->target_type_name));
                    found = true;
                }
                if (!found) {
                    for (const auto& pkg : engine.package_defs) {
                        if (pkg.second->param_constants.count(scast->target_type_name)) {
                            width = static_cast<uint32_t>(pkg.second->param_constants.at(scast->target_type_name));
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) {
                    std::string memb = scast->target_type_name;
                    if (memb.rfind('.') != std::string::npos) memb = memb.substr(memb.rfind('.') + 1);
                    if (Lexer::global_defines.count("RV_" + memb)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines["RV_" + memb], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count(memb)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines[memb], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count("RV_" + scast->target_type_name)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines["RV_" + scast->target_type_name], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    } else if (Lexer::global_defines.count(scast->target_type_name)) {
                        try {
                            width = static_cast<uint32_t>(std::stoul(Lexer::global_defines[scast->target_type_name], nullptr, 0));
                            if (width > 0) found = true;
                        } catch (...) {}
                    }
                }
            }
            LogicVal val = eval(scast->expr.get(), scope);
            if (width == 0) {
                std::string debug = "scope=" + scope + ", target_type_name=" + scast->target_type_name + "; matching params: ";
                for (const auto& kv : engine.param_map) {
                    if (kv.first.find(scast->target_type_name) != std::string::npos) {
                        debug += kv.first + "=" + std::to_string(kv.second) + "; ";
                    }
                }
                throw std::runtime_error("[CAS-DTINPCIL] Size cast bit width must be positive integer per IEEE 1800-2023 section 6.24.1: " + debug);
            }
            return LogicOps::cast_width(val, width, val.is_signed);
        }
        if (scast->kind == CastKind::SIGNED) {
            LogicVal val = eval(scast->expr.get(), scope);
            val.is_signed = true;
            return val;
        }
        if (scast->kind == CastKind::UNSIGNED) {
            LogicVal val = eval(scast->expr.get(), scope);
            val.is_signed = false;
            return val;
        }
        if (scast->kind == CastKind::TYPE) {
            if (auto ucat = dynamic_cast<UnpackedConcatNode*>(scast->expr.get())) {
                const PackedStructType* st_cast = find_struct_type(scast->target_type_name, scope);
                if (st_cast) {
                    return eval_struct_pattern(ucat, *st_cast, scope);
                }
                std::vector<LogicVal> arr_elems = eval_array_expr(ucat, scope);
                LogicVal res = LogicVal::make_known(32, (uint64_t)arr_elems.size());
                res.is_unpacked = true;
                res.unpacked_elements = std::move(arr_elems);
                return res;
            }
            LogicVal val = eval(scast->expr.get(), scope);
            std::string target_type = scast->target_type_name;
            if (target_type == "bit" || target_type == "logic" || target_type == "reg") {
                return LogicOps::cast_width(val, 1, false);
            }
            if (target_type == "int" || target_type == "integer") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(32, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 32, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "shortint") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(16, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 16, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "byte") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(8, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 8, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "longint") {
                if (val.is_real) {
                    int64_t r = (std::isnan(val.real_val) || std::isinf(val.real_val)) ? 0 : std::llround(val.real_val);
                    return LogicVal::make_known(64, static_cast<uint64_t>(r), true);
                }
                LogicVal res = LogicOps::cast_width(val, 64, val.is_signed);
                res.is_signed = true;
                return res;
            }
            if (target_type == "real" || target_type == "shortreal") {
                return LogicVal::make_real(val.to_real());
            }
            if (target_type == "signed") {
                val.is_signed = true;
                return val;
            }
            if (target_type == "unsigned") {
                val.is_signed = false;
                return val;
            }
            std::string scoped_type = scope.empty() ? target_type : (scope + "." + target_type);
            const EnumType* et = nullptr;
            if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_type);
            } else if (engine.enum_types.find(target_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(target_type);
            }
            if (!et) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->enum_typedefs.count(typ)) {
                        const auto& edef = pit->second->enum_typedefs.at(typ);
                        static thread_local EnumType tmp_et;
                        tmp_et.name = typ;
                        tmp_et.width = edef->base_width;
                        tmp_et.is_signed = edef->is_signed;
                        et = &tmp_et;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->enum_typedefs.count(target_type)) {
                            const auto& edef = pkg_pair.second->enum_typedefs.at(target_type);
                            static thread_local EnumType tmp_et;
                            tmp_et.name = target_type;
                            tmp_et.width = edef->base_width;
                            tmp_et.is_signed = edef->is_signed;
                            et = &tmp_et;
                            break;
                        }
                    }
                }
            }
            if (et) {
                return LogicOps::cast_width(val, et->width, et->is_signed);
            }

            // Look up Unpacked Array Type Info
            const UnpackedArrayTypeInfo* uarr = nullptr;
            if (engine.unpacked_array_types.find(scoped_type) != engine.unpacked_array_types.end()) {
                uarr = &engine.unpacked_array_types.at(scoped_type);
            } else if (engine.unpacked_array_types.find(target_type) != engine.unpacked_array_types.end()) {
                uarr = &engine.unpacked_array_types.at(target_type);
            }
            if (!uarr) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->unpacked_array_typedefs.count(typ)) {
                        const auto& ut = pit->second->unpacked_array_typedefs.at(typ);
                        static thread_local UnpackedArrayTypeInfo tmp_uarr;
                        tmp_uarr = {ut.name, ut.elem_type, ut.elem_width, ut.elem_signed, ut.array_size, ut.start_idx, ut.end_idx};
                        uarr = &tmp_uarr;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->unpacked_array_typedefs.count(target_type)) {
                            const auto& ut = pkg_pair.second->unpacked_array_typedefs.at(target_type);
                            static thread_local UnpackedArrayTypeInfo tmp_uarr;
                            tmp_uarr = {ut.name, ut.elem_type, ut.elem_width, ut.elem_signed, ut.array_size, ut.start_idx, ut.end_idx};
                            uarr = &tmp_uarr;
                            break;
                        }
                    }
                }
            }

            // Look up Packed Struct Type Info
            const PackedStructType* st = find_struct_type(target_type, scope);
            if (!st) {
                if (engine.struct_types.find(scoped_type) != engine.struct_types.end()) {
                    st = &engine.struct_types.at(scoped_type);
                } else if (engine.struct_types.find(target_type) != engine.struct_types.end()) {
                    st = &engine.struct_types.at(target_type);
                }
            }
            if (!st) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->struct_typedefs.count(typ)) {
                        const auto& sdef = pit->second->struct_typedefs.at(typ);
                        static thread_local PackedStructType tmp_st;
                        tmp_st.name = typ;
                        tmp_st.total_width = sdef->total_width;
                        tmp_st.is_signed = sdef->is_signed;
                        st = &tmp_st;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->struct_typedefs.count(target_type)) {
                            const auto& sdef = pkg_pair.second->struct_typedefs.at(target_type);
                            static thread_local PackedStructType tmp_st;
                            tmp_st.name = target_type;
                            tmp_st.total_width = sdef->total_width;
                            tmp_st.is_signed = sdef->is_signed;
                            st = &tmp_st;
                            break;
                        }
                    }
                }
            }

            // Look up Simple Type Info (walk up generate/block scopes before falling back to unscoped)
            const SimpleTypeInfo* si = nullptr;
            {
                std::string cur_s = scope;
                while (true) {
                    std::string cand = cur_s.empty() ? target_type : (cur_s + "." + target_type);
                    auto it_si = engine.simple_types.find(cand);
                    if (it_si != engine.simple_types.end()) {
                        si = &it_si->second;
                        break;
                    }
                    if (cur_s.empty()) break;
                    auto dot = cur_s.rfind('.');
                    cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                }
            }
            if (!si) {
                auto colon = target_type.find("::");
                if (colon != std::string::npos) {
                    std::string pkg = target_type.substr(0, colon);
                    std::string typ = target_type.substr(colon + 2);
                    auto pit = engine.package_defs.find(pkg);
                    if (pit != engine.package_defs.end() && pit->second->simple_typedefs.count(typ)) {
                        const auto& styp = pit->second->simple_typedefs.at(typ);
                        static thread_local SimpleTypeInfo tmp_si;
                        tmp_si = {styp.name, styp.base_type, styp.width, styp.is_signed};
                        si = &tmp_si;
                    }
                } else {
                    for (const auto& pkg_pair : engine.package_defs) {
                        if (pkg_pair.second->simple_typedefs.count(target_type)) {
                            const auto& styp = pkg_pair.second->simple_typedefs.at(target_type);
                            static thread_local SimpleTypeInfo tmp_si;
                            tmp_si = {styp.name, styp.base_type, styp.width, styp.is_signed};
                            si = &tmp_si;
                            break;
                        }
                    }
                }
            }
            if (!si && Parser::global_simple_typedefs.count(scoped_type)) {
                static thread_local SimpleTypeInfo tmp_si;
                tmp_si = {target_type, "logic", Parser::global_simple_typedefs.at(scoped_type), false};
                si = &tmp_si;
            } else if (!si && Parser::global_simple_typedefs.count(target_type)) {
                static thread_local SimpleTypeInfo tmp_si;
                tmp_si = {target_type, "logic", Parser::global_simple_typedefs.at(target_type), false};
                si = &tmp_si;
            }

            if (target_type == "string") {
                return LogicVal::make_string(val.to_ascii_string());
            }
            if (target_type == "time" || target_type == "realtime" || target_type == "longint") {
                return LogicOps::cast_width(val, 64, target_type == "longint");
            }
            if (target_type == "integer" || target_type == "int") {
                return LogicOps::cast_width(val, 32, true);
            }
            if (target_type == "shortint") {
                return LogicOps::cast_width(val, 16, true);
            }
            if (target_type == "byte") {
                return LogicOps::cast_width(val, 8, true);
            }
            if (target_type == "bit" || target_type == "logic" || target_type == "reg") {
                return LogicOps::cast_width(val, 1, false);
            }

            std::string scoped_cls = scope.empty() ? target_type : (scope + "." + target_type);
            if (engine.class_defs.count(target_type) || engine.class_defs.count(scoped_cls)) {
                return val;
            }

            if (!uarr && !st && !si) {
                uint32_t param_w = 0;
                if (engine.param_map.count(target_type)) param_w = static_cast<uint32_t>(engine.param_map.at(target_type));
                else if (!scope.empty() && engine.param_map.count(scope + "." + target_type)) param_w = static_cast<uint32_t>(engine.param_map.at(scope + "." + target_type));
                else {
                    for (const auto& pkg : engine.package_defs) {
                        if (pkg.second->param_constants.count(target_type)) {
                            param_w = static_cast<uint32_t>(pkg.second->param_constants.at(target_type));
                            break;
                        }
                    }
                }
                if (param_w > 0) {
                    return LogicOps::cast_width(val, param_w, val.is_signed);
                }
                throw std::runtime_error("[CAS-DTINPCIL] Undefined or unresolved type identifier in static cast per IEEE 1800-2023 section 6.24.1: '" + target_type + "'");
            }

            // Flatten source to bitstream
            std::vector<std::pair<bool, bool>> stream_bits;
            bool got_stream = get_stream_bits(scast->expr.get(), scope, stream_bits);
            if (!got_stream) {
                if (val.is_unpacked) {
                    for (const auto& elem : val.unpacked_elements) {
                        for (int b = (int)elem.width - 1; b >= 0; --b) {
                            stream_bits.push_back({ (bool)((elem.aval >> b) & 1), (bool)((elem.bval >> b) & 1) });
                        }
                    }
                } else {
                    for (int b = (int)val.width - 1; b >= 0; --b) {
                        stream_bits.push_back({ (bool)((val.aval >> b) & 1), (bool)((val.bval >> b) & 1) });
                    }
                }
            }
            uint32_t src_width = (uint32_t)stream_bits.size();

            // Destination 1: Unpacked Array
            if (uarr) {
                uint32_t target_width = uarr->total_bit_width();
                if (src_width != target_width) {
                    throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination type '" + target_type + "' size (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                }
                uint64_t a_all = 0, b_all = 0;
                for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                    if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                    if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                }
                LogicVal res(target_width, a_all, b_all, uarr->elem_signed);
                res.is_unpacked = true;
                res.unpacked_elements.resize(uarr->array_size);
                for (size_t i = 0; i < uarr->array_size; ++i) {
                    uint64_t ea = 0, eb = 0;
                    for (size_t b = 0; b < uarr->elem_width; ++b) {
                        size_t bit_idx = i * uarr->elem_width + b;
                        if (bit_idx < stream_bits.size()) {
                            if (stream_bits[bit_idx].first) ea |= (1ULL << (uarr->elem_width - 1 - b));
                            if (stream_bits[bit_idx].second) eb |= (1ULL << (uarr->elem_width - 1 - b));
                        }
                    }
                    res.unpacked_elements[i] = LogicVal(uarr->elem_width, ea, eb, uarr->elem_signed);
                }
                return res;
            }

            // Destination 2: Packed Struct
            if (st) {
                if (val.is_unpacked) {
                    uint32_t target_width = st->total_width;
                    if (src_width != target_width) {
                        throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination struct '" + target_type + "' width (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                    }
                    uint64_t a_all = 0, b_all = 0;
                    for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                        if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                        if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                    }
                    return LogicVal(target_width, a_all, b_all, st->is_signed);
                } else {
                    return LogicOps::cast_width(val, st->total_width, st->is_signed);
                }
            }

            // Destination 3: Simple Type / Vector Type
            if (si) {
                if (val.is_unpacked) {
                    uint32_t target_width = si->width;
                    if (src_width != target_width) {
                        throw std::runtime_error("[CAS-DTINPCIL] Bit-stream cast source size (" + std::to_string(src_width) + " bits) does not match destination type '" + target_type + "' width (" + std::to_string(target_width) + " bits) per IEEE 1800-2023 section 6.24.3");
                    }
                    uint64_t a_all = 0, b_all = 0;
                    for (size_t b = 0; b < stream_bits.size() && b < 64; ++b) {
                        if (stream_bits[b].first) a_all |= (1ULL << (target_width - 1 - b));
                        if (stream_bits[b].second) b_all |= (1ULL << (target_width - 1 - b));
                    }
                    return LogicVal(target_width, a_all, b_all, si->is_signed);
                } else {
                    return LogicOps::cast_width(val, si->width, si->is_signed);
                }
            }

            return val;
        }
    }

    if (auto method_node = dynamic_cast<MethodCallNode*>(expr)) {
        if (method_node->target_expr) {
            std::string method = method_node->method_name;
            LogicVal tval = eval(method_node->target_expr.get(), scope);
            if (method == "size") {
                if (tval.is_unpacked) {
                    return LogicVal::make_known(32, (uint64_t)tval.unpacked_elements.size());
                }
                if (tval.is_string) {
                    return LogicVal::make_known(32, (uint64_t)tval.str_val.size());
                }
            }
            if (!tval.is_unpacked && tval.aval != 0) {
                auto cl_obj = engine.get_class_object(tval.aval).get();
                if (cl_obj) {
                    if (method == "randomize") {
                        std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                        ClassObject* prev_this = current_this;
                        current_this = cl_obj;
                        bool ok = engine.solver.solve(cl_obj, dummy_inline, scope, [&](ExpressionNode* e) {
                            return eval(e, scope);
                        });
                        current_this = prev_this;
                        return LogicVal::make_known(32, ok ? 1 : 0);
                    }
                    FunctionNode* fn = cl_obj->class_def ? cl_obj->class_def->find_function(method) : nullptr;
                    if (fn) {
                        std::vector<LogicVal> evaluated_args;
                        for (auto& a : method_node->args) evaluated_args.push_back(eval(a.get(), scope));
                        LogicVal res;
                        ClassObject* prev_this = current_this;
                        current_this = cl_obj;
                        eval_function(fn->name, evaluated_args, res);
                        current_this = prev_this;
                        return res;
                    }
                }
            }
        }
        std::string var_name = method_node->var_name;
        if (var_name.empty() && method_node->target_expr) {
            if (auto sma = dynamic_cast<StaticMemberAccessNode*>(method_node->target_expr.get())) {
                var_name = sma->class_type_name + "::" + sma->member_name;
            } else if (auto id = dynamic_cast<IdentifierNode*>(method_node->target_expr.get())) {
                var_name = id->name;
            }
        }

        if (engine.is_semaphore(var_name, scope)) {
            uint64_t handle_id = engine.get_semaphore_handle_id(var_name, scope, current_bp, &context);
            auto sobj = engine.get_semaphore(handle_id);
            if (sobj) {
                if (method_node->method_name == "try_get") {
                    int count = 1;
                    if (!method_node->args.empty()) {
                        LogicVal kval = eval(method_node->args[0].get(), scope);
                        count = kval.is_unknown() ? 0 : (int)kval.aval;
                    }
                    if (sobj->keys >= count) {
                        sobj->keys -= count;
                        return LogicVal::make_known(32, 1);
                    } else {
                        return LogicVal::make_known(32, 0);
                    }
                }
            }
            return LogicVal::make_known(32, 0);
        }

        if (engine.is_mailbox(var_name, scope)) {
            uint64_t handle_id = engine.get_mailbox_handle_id(var_name, scope, current_bp, &context);
            auto mobj = engine.get_mailbox(handle_id);
            if (mobj) {
                if (method_node->method_name == "num") {
                    return LogicVal::make_known(32, (uint64_t)mobj->queue.size());
                }
                if (method_node->method_name == "try_put") {
                    if (!method_node->args.empty()) {
                        LogicVal msg = eval(method_node->args[0].get(), scope);
                        if (mobj->bound > 0 && mobj->queue.size() >= (size_t)mobj->bound) {
                            return LogicVal::make_known(32, 0);
                        }
                        if (!mobj->waiting_get_threads.empty()) {
                            auto front = mobj->waiting_get_threads.front();
                            mobj->waiting_get_threads.pop_front();
                            size_t wpid = front.pid;
                            if (wpid < engine.processes.size()) {
                                auto& wake_bp = engine.processes[wpid];
                                engine.evaluator.write_variable(front.dest_var_name, msg, wake_bp);
                                wake_bp.is_waiting_sync = false;
                                if (!wake_bp.call_stack.empty()) {
                                    wake_bp.call_stack.back().pc++;
                                } else {
                                    wake_bp.pc++;
                                }
                                engine.scheduler.step_process(wpid);
                            }
                        } else {
                            mobj->queue.push_back(msg);
                        }
                        return LogicVal::make_known(32, 1);
                    }
                    return LogicVal::make_known(32, 0);
                }
                if (method_node->method_name == "try_get") {
                    if (mobj->queue.empty()) {
                        return LogicVal::make_known(32, 0);
                    }
                    LogicVal msg = mobj->queue.front();
                    mobj->queue.pop_front();
                    if (!method_node->args.empty()) {
                        if (auto id_node = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            if (current_bp) {
                                engine.evaluator.write_variable(id_node->name, msg, *current_bp);
                            }
                        }
                    }
                    if (!mobj->waiting_put_threads.empty()) {
                        auto front = mobj->waiting_put_threads.front();
                        mobj->waiting_put_threads.pop_front();
                        mobj->queue.push_back(front.val_to_put);
                        size_t wpid = front.pid;
                        if (wpid < engine.processes.size()) {
                            auto& wake_bp = engine.processes[wpid];
                            wake_bp.is_waiting_sync = false;
                            if (!wake_bp.call_stack.empty()) {
                                wake_bp.call_stack.back().pc++;
                            } else {
                                wake_bp.pc++;
                            }
                            engine.scheduler.step_process(wpid);
                        }
                    }
                    return LogicVal::make_known(32, 1);
                }
                if (method_node->method_name == "try_peek") {
                    if (mobj->queue.empty()) {
                        return LogicVal::make_known(32, 0);
                    }
                    LogicVal msg = mobj->queue.front();
                    if (!method_node->args.empty()) {
                        if (auto id_node = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            if (current_bp) {
                                engine.evaluator.write_variable(id_node->name, msg, *current_bp);
                            }
                        }
                    }
                    return LogicVal::make_known(32, 1);
                }
            }
            return LogicVal::make_known(32, 0);
        }

        ClassObject* cl_obj = nullptr;
        if (var_name == "this" || var_name == "super") {
            cl_obj = current_this;
        } else {
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                    local->is_class_handle = true;
                    local->class_type_name = local->type_name;
                    cl_obj = engine.get_class_object(local->value.aval).get();
                }
            }
            if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && (local->is_class_handle || (!local->type_name.empty() && engine.get_class_def(local->type_name)))) {
                        local->is_class_handle = true;
                        local->class_type_name = local->type_name;
                        cl_obj = engine.get_class_object(local->value.aval).get();
                        break;
                    }
                }
            }
            if (!cl_obj) {
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                    cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                }
            }
            if (!cl_obj && var_name.find('.') != std::string::npos) {
                size_t last_dot = var_name.rfind('.');
                std::string base_path = var_name.substr(0, last_dot);
                std::string prop = var_name.substr(last_dot + 1);
                MemberAccessNode sub_man(base_path, prop);
                LogicVal handle_val = eval(&sub_man, scope);
                if (!handle_val.is_unknown() && handle_val.aval != 0) {
                    cl_obj = engine.get_class_object(handle_val.aval).get();
                }
            }
        }
        if (!cl_obj) {
            std::string hier_fn = var_name + "." + method_node->method_name;
            FunctionNode* target_fn = nullptr;
            if (engine.function_map.count(hier_fn)) {
                target_fn = engine.function_map.at(hier_fn);
            } else if (!scope.empty() && engine.function_map.count(scope + "." + hier_fn)) {
                target_fn = engine.function_map.at(scope + "." + hier_fn);
            }
            if (target_fn) {
                std::vector<LogicVal> evaluated_args;
                std::vector<ExpressionNode*> raw_args;
                for (auto& a : method_node->args) {
                    evaluated_args.push_back(eval(a.get(), scope));
                    raw_args.push_back(a.get());
                }
                LogicVal res;
                std::string fn_key = engine.function_map.count(hier_fn) ? hier_fn : (scope + "." + hier_fn);
                if (eval_function(fn_key, evaluated_args, res, raw_args)) {
                    return res;
                }
            }
        }
        if (cl_obj) {
            if (method_node->method_name == "randomize") {
                std::vector<std::unique_ptr<ExpressionNode>> dummy_inline;
                ClassObject* prev_this = current_this;
                current_this = cl_obj;
                bool ok = engine.solver.solve(cl_obj, dummy_inline, scope, [&](ExpressionNode* e) {
                    return eval(e, scope);
                });
                current_this = prev_this;
                return LogicVal::make_known(32, ok ? 1 : 0);
            }
            FunctionNode* fn = nullptr;
            if (var_name == "super") {
                if (cl_obj->class_def && cl_obj->class_def->base_class) {
                    fn = cl_obj->class_def->base_class->find_function(method_node->method_name);
                }
            } else {
                std::string static_type = "";
                if (var_name == "this") static_type = cl_obj->class_type_name;
                else {
                    if (context.has_active_frame()) {
                        LocalVar* local = context.lookup_local(var_name);
                        if (local && local->is_class_handle) static_type = local->class_type_name;
                    }
                    if (static_type.empty() && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(var_name);
                            if (local && local->is_class_handle) { static_type = local->class_type_name; break; }
                        }
                    }
                    if (static_type.empty()) {
                        size_t nid = engine.get_net_id(scope, var_name);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle) {
                            static_type = engine.get_class_type(var_name, scope);
                        }
                    }
                }
                const ClassNode* static_def = !static_type.empty() ? engine.get_class_def(static_type) : cl_obj->class_def;
                bool is_virt = false;
                if (static_def) is_virt = static_def->is_method_virtual(method_node->method_name);
                else if (cl_obj->class_def) is_virt = cl_obj->class_def->is_method_virtual(method_node->method_name);

                if (is_virt && cl_obj->class_def) {
                    fn = cl_obj->class_def->dispatch_function(method_node->method_name);
                } else if (static_def) {
                    fn = static_def->find_function(method_node->method_name);
                } else if (cl_obj->class_def) {
                    fn = cl_obj->class_def->find_function(method_node->method_name);
                }
            }

            if (fn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : method_node->args) arg_vals.push_back(eval(a.get(), scope));
                LogicVal res;
                if (fn->is_static) {
                    if (eval_static_class_method(cl_obj->class_type_name, fn, arg_vals, res, &method_node->args, scope)) {
                        return res;
                    }
                } else if (eval_class_method(cl_obj, fn, arg_vals, res)) {
                    return res;
                }
            }
        }
        CovergroupInstance* cg_inst = nullptr;
        if (!cl_obj) {
            uint64_t handle_id = 0;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_covergroup_handle) {
                    handle_id = local->value.aval;
                }
            }
            if (handle_id == 0 && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_covergroup_handle) {
                        handle_id = local->value.aval;
                        break;
                    }
                }
            }
            if (handle_id == 0) {
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1 && engine.netlist[nid].is_covergroup_handle) {
                    handle_id = engine.netlist[nid].value.aval;
                }
            }
            if (handle_id != 0) {
                cg_inst = engine.get_covergroup_instance(handle_id).get();
            }
        }
        if (cg_inst) {
            if (method_node->method_name == "get_coverage" || method_node->method_name == "get_inst_coverage") {
                double cov = cg_inst->get_coverage();
                return LogicVal::make_real(cov);
            }
            if (method_node->method_name == "sample") {
                cg_inst->sample([&](ExpressionNode* e, const std::string& sc) {
                    return eval(e, sc.empty() ? scope : sc);
                });
                return LogicVal::make_known(32, 0);
            }
        }

        std::vector<LogicVal> array_elems;
        uint32_t a_elem_width = 32;
        bool a_is_signed = false;
        bool is_array = get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed);
        std::string method = method_node->method_name;

        if (method == "sum" || method == "product" || method == "and" || method == "or" || method == "xor") {
            if (method_node->args.size() > 1) {
                throw std::runtime_error("[CAS-DTINPCIL] Array reduction method '" + method + "' accepts at most one iterator argument per IEEE 1800-2023 section 7.12");
            }
            if (!is_array) {
                throw std::runtime_error("[CAS-DTINPCIL] Array reduction method '" + method + "' called on non-array target '" + var_name + "' per IEEE 1800-2023 section 7.12");
            }
            std::string iter_name = "item";
            if (!method_node->args.empty()) {
                if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                    iter_name = id->name;
                }
            }
            return eval_array_reduction(method, array_elems, a_elem_width, a_is_signed, method_node->with_expr.get(), iter_name, scope);
        }

        if (is_array) {
            std::string iter_name = "item";
            if (!method_node->args.empty()) {
                if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                    iter_name = id->name;
                }
            }
            if (method == "min" || method == "max" ||
                method == "unique" || method == "unique_index" ||
                method == "find" || method == "find_index" || method == "find_first" || method == "find_last" ||
                method == "find_first_index" || method == "find_last_index") {
                auto loc_res = eval_array_locator(method, array_elems, a_elem_width, a_is_signed, method_node->with_expr.get(), iter_name, scope);
                LogicVal res(a_elem_width, 0, 0);
                res.is_unpacked = true;
                res.unpacked_elements = std::move(loc_res);
                return res;
            }
        }

        QueueObject* q = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_queue) q = &local->queue_data;
        }
        if (!q && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_queue) {
                    q = &local->queue_data;
                    break;
                }
            }
        }
        if (!q) {
            q = engine.get_queue(var_name, scope);
        }
        if (!q && var_name.find('.') != std::string::npos) {
            size_t sdot = var_name.rfind('.');
            std::string obj_n = var_name.substr(0, sdot);
            std::string prop_n = var_name.substr(sdot + 1);
            ClassObject* cl_obj = nullptr;
            if (obj_n == "this" || obj_n == "super") {
                cl_obj = current_this;
            } else {
                if (context.has_active_frame()) {
                    LocalVar* local = context.lookup_local(obj_n);
                    if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                }
                if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        LocalVar* local = it->local_frame.get_var(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                    }
                }
                if (!cl_obj) {
                    size_t nid = engine.get_net_id(scope, obj_n);
                    if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                        cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                    }
                }
            }
            if (cl_obj) {
                if (!cl_obj->has_queue(prop_n) && cl_obj->class_def) {
                    if (const auto* mv = cl_obj->class_def->find_member_var(prop_n)) {
                        if (mv->is_queue) {
                            cl_obj->queues[prop_n] = QueueObject(prop_n, mv->width, mv->is_signed);
                        }
                    }
                }
                q = cl_obj->get_queue(prop_n);
            }
        }

        if (q) {
            std::string method = method_node->method_name;
            if (method == "size") {
                return LogicVal::make_known(32, q->size());
            } else if (method == "pop_front") {
                return q->pop_front();
            } else if (method == "pop_back") {
                return q->pop_back();
            } else if (method == "delete") {
                if (method_node->args.empty()) {
                    q->delete_all();
                } else {
                    LogicVal idx_v = eval(method_node->args[0].get(), scope);
                    if (!idx_v.is_unknown()) {
                        int64_t idx = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
                        q->delete_at(idx);
                    }
                }
                return LogicVal::make_known(32, 0);
            } else if (method == "push_back") {
                if (!method_node->args.empty()) {
                    LogicVal v = eval(method_node->args[0].get(), scope);
                    q->push_back(v);
                }
                return LogicVal::make_known(32, q->size());
            } else if (method == "push_front") {
                if (!method_node->args.empty()) {
                    LogicVal v = eval(method_node->args[0].get(), scope);
                    q->push_front(v);
                }
                return LogicVal::make_known(32, q->size());
            }
        }

        DynamicArrayObject* da = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_dynamic_array) da = &local->dyn_array_data;
        }
        if (!da && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_dynamic_array) {
                    da = &local->dyn_array_data;
                    break;
                }
            }
        }
        if (!da && current_this && current_this->has_dynamic_array(var_name)) {
            da = current_this->get_dynamic_array(var_name);
        }
        if (!da) {
            da = engine.get_dynamic_array(var_name, scope);
        }

        if (da) {
            std::string method = method_node->method_name;
            if (method == "size") {
                return LogicVal::make_known(32, da->size());
            } else if (method == "delete") {
                da->delete_all();
                return LogicVal::make_known(32, 0);
            }
        }

        AssociativeArrayObject* assoc = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_associative_array) assoc = &local->assoc_array_data;
        }
        if (!assoc && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_associative_array) {
                    assoc = &local->assoc_array_data;
                    break;
                }
            }
        }
        if (!assoc) {
            assoc = engine.get_assoc_array(var_name, scope);
        }

        if (assoc) {
            std::string method = method_node->method_name;
            if (method == "size" || method == "num") {
                return LogicVal::make_known(32, assoc->size());
            } else if (method == "exists") {
                if (!method_node->args.empty()) {
                    LogicVal k = eval(method_node->args[0].get(), scope);
                    if (assoc->is_string_key) {
                        return LogicVal::make_known(1, assoc->exists(k.to_ascii_string()) ? 1 : 0);
                    } else {
                        uint64_t key = k.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            key &= ((1ULL << assoc->key_width) - 1);
                        }
                        return LogicVal::make_known(1, assoc->exists(key) ? 1 : 0);
                    }
                }
                return LogicVal::make_known(1, 0);
            } else if (method == "first" || method == "last") {
                bool is_first = (method == "first");
                if (assoc->is_string_key) {
                    std::string out_k;
                    bool ok = is_first ? assoc->first(out_k) : assoc->last(out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = out_k;
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) { lv->value = sv; written = true; }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) { lv->value = sv; written = true; break; }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    engine.netlist[net_id].set(sv);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                } else {
                    uint64_t out_k = 0;
                    bool ok = is_first ? assoc->first(out_k) : assoc->last(out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) {
                                    lv->value = LogicOps::cast_width(LogicVal(64, out_k, 0), lv->width, lv->is_signed);
                                    written = true;
                                }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) {
                                        lv->value = LogicOps::cast_width(LogicVal(64, out_k, 0), lv->width, lv->is_signed);
                                        written = true;
                                        break;
                                    }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    LogicVal casted = LogicOps::cast_width(LogicVal(64, out_k, 0), engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                    engine.netlist[net_id].set(casted);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                }
            } else if (method == "next" || method == "prev") {
                bool is_next = (method == "next");
                if (assoc->is_string_key) {
                    std::string in_out_k;
                    if (!method_node->args.empty()) {
                        LogicVal kv = eval(method_node->args[0].get(), scope);
                        in_out_k = kv.to_ascii_string();
                    }
                    bool ok = is_next ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            LogicVal sv;
                            sv.is_string = true;
                            sv.str_val = in_out_k;
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) { lv->value = sv; written = true; }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) { lv->value = sv; written = true; break; }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    engine.netlist[net_id].set(sv);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                } else {
                    uint64_t in_out_k = 0;
                    if (!method_node->args.empty()) {
                        LogicVal kv = eval(method_node->args[0].get(), scope);
                        in_out_k = kv.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            in_out_k &= ((1ULL << assoc->key_width) - 1);
                        }
                    }
                    bool ok = is_next ? assoc->next(in_out_k) : assoc->prev(in_out_k);
                    if (ok && !method_node->args.empty()) {
                        if (auto id = dynamic_cast<IdentifierNode*>(method_node->args[0].get())) {
                            bool written = false;
                            if (context.has_active_frame()) {
                                LocalVar* lv = context.lookup_local(id->name);
                                if (lv) {
                                    lv->value = LogicOps::cast_width(LogicVal(64, in_out_k, 0), lv->width, lv->is_signed);
                                    written = true;
                                }
                            }
                            if (!written && current_bp && !current_bp->call_stack.empty()) {
                                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                    LocalVar* lv = it->local_frame.get_var(id->name);
                                    if (lv) {
                                        lv->value = LogicOps::cast_width(LogicVal(64, in_out_k, 0), lv->width, lv->is_signed);
                                        written = true;
                                        break;
                                    }
                                }
                            }
                            if (!written) {
                                size_t net_id = engine.get_net_id(scope, id->name);
                                if (net_id != (size_t)-1) {
                                    LogicVal casted = LogicOps::cast_width(LogicVal(64, in_out_k, 0), engine.netlist[net_id].width, engine.netlist[net_id].is_signed);
                                    engine.netlist[net_id].set(casted);
                                }
                            }
                        }
                    }
                    return LogicVal::make_known(32, ok ? 1 : 0, true);
                }
            } else if (method == "delete") {
                if (method_node->args.empty()) {
                    assoc->delete_all();
                } else {
                    LogicVal k = eval(method_node->args[0].get(), scope);
                    if (assoc->is_string_key) {
                        assoc->delete_key(k.to_ascii_string());
                    } else {
                        uint64_t key = k.aval;
                        if (assoc->key_width < 64 && assoc->key_width > 0) {
                            key &= ((1ULL << assoc->key_width) - 1);
                        }
                        assoc->delete_key(key);
                    }
                }
                return LogicVal::make_known(32, 0);
            }
        }

        // IEEE 1800-2023 Â§6.16: String Built-in Methods
        std::string sm = method_node->method_name;
        if (sm == "len" || sm == "putc" || sm == "getc" || sm == "toupper" || sm == "tolower" ||
            sm == "compare" || sm == "icompare" || sm == "substr" || sm == "atoi" ||
            sm == "atohex" || sm == "atooct" || sm == "atobin" || sm == "atoreal") {

            LocalVar* local_target = nullptr;
            size_t net_target_id = (size_t)-1;
            LogicVal str_val;
            bool found_target = false;
            std::string var_tname = "";

            if (context.has_active_frame()) {
                local_target = context.lookup_local(var_name);
                if (local_target) {
                    str_val = local_target->value;
                    var_tname = local_target->type_name;
                    found_target = true;
                }
            }
            if (!found_target && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* lv = it->local_frame.get_var(var_name);
                    if (lv) {
                        local_target = lv;
                        str_val = lv->value;
                        var_tname = lv->type_name;
                        found_target = true;
                        break;
                    }
                }
            }
            if (!found_target) {
                size_t nid = engine.get_net_id(scope, var_name);
                if (nid != (size_t)-1) {
                    net_target_id = nid;
                    str_val = engine.netlist[nid].value;
                    var_tname = engine.netlist[nid].type_name;
                    found_target = true;
                }
            }
            if (!found_target && current_this && current_this->has_property(var_name)) {
                str_val = current_this->get_property(var_name);
                found_target = true;
            }

            if (!found_target) {
                std::string cur_s = scope;
                while (true) {
                    std::string s_id = cur_s.empty() ? var_name : (cur_s + "." + var_name);
                    if (engine.param_val_map.count(s_id)) {
                        str_val = engine.param_val_map.at(s_id);
                        var_tname = "string";
                        found_target = true;
                        break;
                    }
                    if (cur_s.empty()) break;
                    auto d = cur_s.rfind('.');
                    if (d == std::string::npos) cur_s.clear();
                    else cur_s = cur_s.substr(0, d);
                }
            }

            if (!found_target) {
                size_t b_open = var_name.find('[');
                if (b_open != std::string::npos && var_name.back() == ']') {
                    std::string base_id = var_name.substr(0, b_open);
                    std::string idx_str = var_name.substr(b_open + 1, var_name.size() - b_open - 2);
                    std::unique_ptr<ExpressionNode> idx_expr;
                    if (!idx_str.empty() && (std::isdigit(idx_str[0]) || idx_str[0] == '-')) {
                        idx_expr = std::make_unique<NumberNode>(std::stoll(idx_str), 32);
                    } else if (!idx_str.empty()) {
                        idx_expr = std::make_unique<IdentifierNode>(idx_str);
                    }
                    if (idx_expr) {
                        try {
                            IndexSelectNode isn(base_id, std::move(idx_expr));
                            str_val = eval(&isn, scope);
                            var_tname = "string";
                            found_target = true;
                        } catch (...) {}
                    }
                }
            }

            if (!found_target || (!str_val.is_string && var_tname != "string")) {
                throw std::runtime_error("[CAS-DTINPCIL] Non-string target '" + var_name + "' called string method '" + sm + "()' per IEEE 1800-2023 section 6.16");
            }

            if (sm == "len") {
                return LogicVal::make_known(32, (uint64_t)str_val.str_val.size(), true);
            }
            if (sm == "toupper") {
                std::string s = str_val.str_val;
                for (char& c : s) c = (char)std::toupper((unsigned char)c);
                return LogicVal::make_string(s);
            }
            if (sm == "tolower") {
                std::string s = str_val.str_val;
                for (char& c : s) c = (char)std::tolower((unsigned char)c);
                return LogicVal::make_string(s);
            }
            if (sm == "getc") {
                int idx = 0;
                if (!method_node->args.empty()) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    idx = (int)iv.to_signed();
                }
                if (idx < 0 || idx >= (int)str_val.str_val.size()) {
                    return LogicVal::make_known(32, 0);
                }
                uint8_t byte_val = (uint8_t)str_val.str_val[idx];
                return LogicVal::make_known(32, byte_val);
            }
            if (sm == "putc") {
                if (method_node->args.size() >= 2) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    LogicVal cv = eval(method_node->args[1].get(), scope);
                    int idx = (int)iv.to_signed();
                    if (idx >= 0 && idx < (int)str_val.str_val.size()) {
                        str_val.str_val[idx] = (char)(cv.aval & 0xFF);
                        if (local_target) {
                            local_target->value = str_val;
                        } else if (net_target_id != (size_t)-1) {
                            engine.netlist[net_target_id].set(str_val);
                        } else if (current_this) {
                            current_this->set_property(var_name, str_val);
                        }
                    }
                }
                return LogicVal::make_known(32, 0);
            }
            if (sm == "compare") {
                std::string cmp_s = "";
                if (!method_node->args.empty()) {
                    LogicVal sv = eval(method_node->args[0].get(), scope);
                    cmp_s = sv.str_val;
                }
                int res = 0;
                if (str_val.str_val < cmp_s) res = -1;
                else if (str_val.str_val > cmp_s) res = 1;
                return LogicVal::make_known(32, (uint64_t)(int64_t)res, true);
            }
            if (sm == "icompare") {
                std::string cmp_s = "";
                if (!method_node->args.empty()) {
                    LogicVal sv = eval(method_node->args[0].get(), scope);
                    cmp_s = sv.str_val;
                }
                std::string s1_up = str_val.str_val;
                std::string s2_up = cmp_s;
                for (char& c : s1_up) c = (char)std::toupper((unsigned char)c);
                for (char& c : s2_up) c = (char)std::toupper((unsigned char)c);
                int res = 0;
                if (s1_up < s2_up) res = -1;
                else if (s1_up > s2_up) res = 1;
                return LogicVal::make_known(32, (uint64_t)(int64_t)res, true);
            }
            if (sm == "substr") {
                int i = 0, j = 0;
                if (method_node->args.size() >= 2) {
                    LogicVal iv = eval(method_node->args[0].get(), scope);
                    LogicVal jv = eval(method_node->args[1].get(), scope);
                    i = (int)iv.to_signed();
                    j = (int)jv.to_signed();
                }
                if (i < 0 || j < i || j >= (int)str_val.str_val.size()) {
                    return LogicVal::make_string("");
                }
                return LogicVal::make_string(str_val.str_val.substr(i, j - i + 1));
            }
            if (sm == "atoi") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    bool neg = false;
                    if (k < s.size() && (s[k] == '+' || s[k] == '-')) {
                        if (s[k] == '-') neg = true;
                        k++;
                    }
                    int64_t acc = 0;
                    while (k < s.size() && (std::isdigit((unsigned char)s[k]) || s[k] == '_')) {
                        if (s[k] != '_') {
                            acc = acc * 10 + (s[k] - '0');
                        }
                        k++;
                    }
                    if (neg) acc = -acc;
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atohex") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    if (k + 1 < s.size() && s[k] == '0' && (s[k+1] == 'x' || s[k+1] == 'X')) k += 2;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c >= '0' && c <= '9') acc = (acc << 4) | (c - '0');
                        else if (c >= 'a' && c <= 'f') acc = (acc << 4) | (c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F') acc = (acc << 4) | (c - 'A' + 10);
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atooct") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c >= '0' && c <= '7') acc = (acc << 3) | (c - '0');
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atobin") {
                int32_t val = 0;
                try {
                    std::string s = str_val.str_val;
                    size_t k = 0;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '_')) k++;
                    int64_t acc = 0;
                    while (k < s.size()) {
                        char c = s[k++];
                        if (c == '_') continue;
                        if (c == '0' || c == '1') acc = (acc << 1) | (c - '0');
                        else break;
                    }
                    val = (int32_t)acc;
                } catch (...) {}
                return LogicVal::make_known(32, (uint64_t)(int64_t)val, true);
            }
            if (sm == "atoreal") {
                double r = 0.0;
                try {
                    r = std::stod(str_val.str_val);
                } catch (...) {}
                return LogicVal::make_real(r);
            }
        }
        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);

        std::string type_name = "";
        if (current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && !local->type_name.empty()) {
                    type_name = local->type_name;
                    break;
                }
            }
        }
        if (type_name.empty() && context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && !local->type_name.empty()) type_name = local->type_name;
        }
        if (type_name.empty()) {
            if (engine.var_to_enum_type.find(scoped_var) != engine.var_to_enum_type.end()) {
                type_name = engine.var_to_enum_type.at(scoped_var);
            } else if (engine.var_to_enum_type.find(var_name) != engine.var_to_enum_type.end()) {
                type_name = engine.var_to_enum_type.at(var_name);
            } else if (engine.net_map.find(scoped_var) != engine.net_map.end()) {
                type_name = engine.netlist[engine.net_map.at(scoped_var)].type_name;
            } else if (engine.net_map.find(var_name) != engine.net_map.end()) {
                type_name = engine.netlist[engine.net_map.at(var_name)].type_name;
            }
        }

        const EnumType* et = nullptr;
        std::string scoped_type = scope.empty() ? type_name : (scope + "." + type_name);
        if (!type_name.empty()) {
            if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_type);
            } else if (engine.enum_types.find(type_name) != engine.enum_types.end()) {
                et = &engine.enum_types.at(type_name);
            }
        }
        if (!et) {
            if (engine.enum_types.find(scoped_var) != engine.enum_types.end()) {
                et = &engine.enum_types.at(scoped_var);
            } else if (engine.enum_types.find(var_name) != engine.enum_types.end()) {
                et = &engine.enum_types.at(var_name);
            }
        }

        if (!et) return LogicVal::make_x(1);

        LogicVal cur_val;
        if (method_node->target_expr) {
            cur_val = eval(method_node->target_expr.get(), scope);
        } else {
            IdentifierNode id_expr(var_name);
            cur_val = eval(&id_expr, scope);
        }

        std::string mname = method_node->method_name;
        if (mname == "name") {
            std::string name_str = et->get_name(cur_val);
            return LogicVal::make_string(name_str);
        } else if (mname == "num") {
            return LogicVal::make_known(32, (uint64_t)et->members.size());
        } else if (mname == "first") {
            return et->first();
        } else if (mname == "last") {
            return et->last();
        } else if (mname == "next") {
            int64_t n = 1;
            if (!method_node->args.empty() && method_node->args[0]) {
                LogicVal n_val = eval(method_node->args[0].get(), scope);
                n = (int64_t)n_val.aval;
            }
            return et->next(cur_val, n);
        } else if (mname == "prev") {
            int64_t n = 1;
            if (!method_node->args.empty() && method_node->args[0]) {
                LogicVal n_val = eval(method_node->args[0].get(), scope);
                n = (int64_t)n_val.aval;
            }
            return et->prev(cur_val, n);
        }
        return LogicVal::make_x(et->width);
    }

    if (auto member_node = dynamic_cast<MemberAccessNode*>(expr)) {
        if (member_node->var_name.empty() && member_node->index_expr) {
            LogicVal base_val = eval(member_node->index_expr.get(), scope);
            if (!base_val.is_unpacked && base_val.aval != 0) {
                auto cl_obj = engine.get_class_object(base_val.aval);
                if (cl_obj) {
                    if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_node->member_name)) {
                        return engine.get_class_static_var(cl_obj->class_type_name, member_node->member_name);
                    }
                    return cl_obj->get_property(member_node->member_name);
                }
            }
            const PackedStructType* st = find_struct_type_by_member("", member_node->member_name, base_val.width, scope);
            if (st) {
                const StructMember* sm = st->get_member(member_node->member_name);
                if (sm) {
                    uint32_t m_offset = sm->offset;
                    uint32_t m_width = sm->width;
                    if (member_node->has_member_select) {
                        if (member_node->is_part_select) {
                            uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                            uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                            uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                            uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                            m_offset += eff_lsb;
                            m_width = w;
                        } else {
                            uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                            if (sm && sm->elem_width > 1) {
                                int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                if (rel >= 0) {
                                    m_offset += (uint32_t)(rel * sm->elem_width);
                                    m_width = sm->elem_width;
                                }
                            } else {
                                m_offset += (uint32_t)b_idx;
                                m_width = 1;
                            }
                        }
                    }
                    return base_val.extract_slice(m_offset, m_width);
                }
            }
            return base_val;
        }

        if (member_node->index_expr) {
            LogicVal idx_v = eval(member_node->index_expr.get(), scope);
            if (!idx_v.is_unknown()) {
                int64_t addr = (int64_t)idx_v.aval;
                LocalVar* local_arr = nullptr;
                if (context.has_active_frame()) local_arr = context.lookup_local(member_node->var_name);
                if (!local_arr && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        local_arr = it->local_frame.get_var(member_node->var_name);
                        if (local_arr) break;
                    }
                }
                if (local_arr) {
                    uint64_t handle_id = 0;
                    if (local_arr->is_unpacked_array) {
                        int64_t rel_idx = addr - local_arr->arr_start_idx;
                        if (rel_idx >= 0 && (size_t)rel_idx < local_arr->unpacked_elements.size()) {
                            handle_id = local_arr->unpacked_elements[rel_idx].aval;
                        }
                    } else if (local_arr->is_dynamic_array) {
                        if (addr >= 0 && (size_t)addr < local_arr->dyn_array_data.elements.size()) {
                            handle_id = local_arr->dyn_array_data.elements[addr].aval;
                        }
                    } else if (local_arr->is_queue) {
                        if (addr >= 0 && (size_t)addr < local_arr->queue_data.elements.size()) {
                            handle_id = local_arr->queue_data.elements[addr].aval;
                        }
                    }
                    if (handle_id == 0) {
                        std::string elem_vname = member_node->var_name + "[" + std::to_string(addr) + "]";
                        LocalVar* elem_lv = context.has_active_frame() ? context.lookup_local(elem_vname) : nullptr;
                        if (!elem_lv && current_bp && !current_bp->call_stack.empty()) {
                            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                elem_lv = it->local_frame.get_var(elem_vname);
                                if (elem_lv) break;
                            }
                        }
                        if (elem_lv && elem_lv->is_class_handle) {
                            handle_id = elem_lv->value.aval;
                        }
                    }
                    if (handle_id != 0) {
                        auto cl_obj = engine.get_class_object(handle_id);
                        if (cl_obj) {
                            if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_node->member_name)) {
                                return engine.get_class_static_var(cl_obj->class_type_name, member_node->member_name);
                            }
                            return cl_obj->get_property(member_node->member_name);
                        }
                    }
                }
                std::string scoped_mem = scope.empty() ? member_node->var_name : (scope + "." + member_node->var_name);
                auto it = engine.memory_map.find(scoped_mem);
                if (it == engine.memory_map.end()) {
                    std::string cur_s = scope;
                    while (!cur_s.empty() && engine.memory_map.find(cur_s + "." + member_node->var_name) == engine.memory_map.end()) {
                        auto dot = cur_s.rfind('.');
                        if (dot == std::string::npos) cur_s = "";
                        else cur_s = cur_s.substr(0, dot);
                    }
                    if (!cur_s.empty()) it = engine.memory_map.find(cur_s + "." + member_node->var_name);
                    else if (engine.memory_map.find(member_node->var_name) != engine.memory_map.end()) {
                        it = engine.memory_map.find(member_node->var_name);
                    }
                }
                if (it != engine.memory_map.end()) {
                    LogicVal cur_word = it->second.get_word(addr);
                    std::string type_name = "";
                    if (engine.var_to_struct_type.find(it->first) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(it->first);
                    } else if (engine.var_to_struct_type.find(member_node->var_name) != engine.var_to_struct_type.end()) {
                        type_name = engine.var_to_struct_type.at(member_node->var_name);
                    }
                    std::string first_part = member_node->member_name;
                    auto dp = first_part.find('.');
                    if (dp != std::string::npos) first_part = first_part.substr(0, dp);
                    const PackedStructType* st = find_struct_type_by_member(type_name, first_part, cur_word.width, scope);
                    if (!st && !type_name.empty()) st = find_struct_type(type_name, scope);
                    if (st) {
                        const PackedStructType* cur_st = st;
                        std::string remaining = member_node->member_name;
                        uint32_t m_offset = 0;
                        uint32_t m_width = cur_word.width;
                        bool resolved = false;
                        const StructMember* sm = nullptr;
                        while (!remaining.empty() && cur_st) {
                            std::string part = remaining;
                            std::string next_part = "";
                            auto d_pos = remaining.find('.');
                            if (d_pos != std::string::npos) {
                                part = remaining.substr(0, d_pos);
                                next_part = remaining.substr(d_pos + 1);
                            }
                            sm = cur_st->get_member(part);
                            if (!sm) break;
                            m_offset += sm->offset;
                            m_width = sm->width;
                            if (next_part.empty()) {
                                resolved = true;
                                break;
                            }
                            std::string nfirst = next_part;
                            auto ndp = nfirst.find('.');
                            if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                            const PackedStructType* nst = find_struct_type(sm->type_name, scope);
                            if (!nst || (sm->width > 0 && nst->total_width != sm->width)) {
                                const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                                if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                                if (by_m) nst = by_m;
                            }
                            cur_st = nst;
                            remaining = next_part;
                        }
                        if (resolved) {
                            if (member_node->has_member_select) {
                                if (member_node->is_part_select) {
                                    uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                                    uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                                    uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                    uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                    m_offset += eff_lsb;
                                    m_width = w;
                                } else {
                                    uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                                    if (sm && sm->elem_width > 1) {
                                        int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                        if (rel >= 0) {
                                            m_offset += (uint32_t)(rel * sm->elem_width);
                                            m_width = sm->elem_width;
                                        }
                                    } else {
                                        m_offset += (uint32_t)b_idx;
                                        m_width = 1;
                                    }
                                }
                            }
                            return cur_word.extract_slice(m_offset, m_width);
                        }
                    }
                }
                std::string inst_net = member_node->var_name + "[" + std::to_string(addr) + "]." + member_node->member_name;
                size_t inst_nid = engine.get_net_id(scope, inst_net);
                if (inst_nid != (size_t)-1) {
                    return (preponed_override && inst_nid < preponed_override->size())
                           ? (*preponed_override)[inst_nid]
                           : engine.netlist[inst_nid].value;
                }
                size_t nid = engine.get_net_id(scope, member_node->var_name);
                std::string mem_path = member_node->member_name;
                std::string lookup_vname = member_node->var_name;
                if (nid == (size_t)-1) {
                    auto dpos = member_node->var_name.find('.');
                    if (dpos != std::string::npos) {
                        lookup_vname = member_node->var_name.substr(0, dpos);
                        mem_path = member_node->var_name.substr(dpos + 1) + "." + mem_path;
                        nid = engine.get_net_id(scope, lookup_vname);
                    }
                }
                if (nid == (size_t)-1) {
                    LogicVal p_val;
                    std::string p_key;
                    bool found_p = false;
                    std::string scoped_pv = scope.empty() ? lookup_vname : (scope + "." + lookup_vname);
                    if (engine.param_val_map.count(scoped_pv)) { p_val = engine.param_val_map.at(scoped_pv); p_key = scoped_pv; found_p = true; }
                    else if (engine.param_val_map.count(lookup_vname)) { p_val = engine.param_val_map.at(lookup_vname); p_key = lookup_vname; found_p = true; }
                    else if (current_bp) {
                        for (const auto& pkg : current_bp->active_wildcard_imports) {
                            std::string qn = pkg + "::" + lookup_vname;
                            if (engine.param_val_map.count(qn)) { p_val = engine.param_val_map.at(qn); p_key = qn; found_p = true; break; }
                        }
                    }
                    if (found_p && p_val.width > 0) {
                        auto it_pvdm = engine.var_dimensions.find(p_key);
                        if (it_pvdm == engine.var_dimensions.end()) it_pvdm = engine.var_dimensions.find(lookup_vname);
                        uint32_t ew = 1;
                        int64_t elem_idx = addr;
                        if (it_pvdm != engine.var_dimensions.end() && !it_pvdm->second.dimensions.empty()) {
                            uint32_t d0_sz = (uint32_t)it_pvdm->second.dimensions[0].size();
                            if (d0_sz > 0 && p_val.width >= d0_sz && (p_val.width % d0_sz == 0)) ew = p_val.width / d0_sz;
                            if (it_pvdm->second.dimensions[0].left < it_pvdm->second.dimensions[0].right) {
                                elem_idx = it_pvdm->second.dimensions[0].right - elem_idx;
                            } else if (it_pvdm->second.dimensions[0].low() > 0 && elem_idx >= it_pvdm->second.dimensions[0].low()) {
                                elem_idx -= it_pvdm->second.dimensions[0].low();
                            }
                        }
                        if (elem_idx >= 0 && (uint64_t)(elem_idx * ew) < p_val.width) {
                            LogicVal cur_word = p_val.extract_slice((uint32_t)(elem_idx * ew), ew);
                            std::string tname = engine.var_to_struct_type.count(p_key) ? engine.var_to_struct_type.at(p_key) : (engine.var_to_struct_type.count(lookup_vname) ? engine.var_to_struct_type.at(lookup_vname) : "");
                            const PackedStructType* st = find_struct_type_by_member(tname, mem_path, cur_word.width, scope);
                            if (!st && !tname.empty()) st = find_struct_type(tname, scope);
                            if (st) {
                                const StructMember* sm = st->get_member(mem_path);
                                if (sm) return cur_word.extract_slice(sm->offset, sm->width);
                            }
                        }
                    }
                }
                if (nid != (size_t)-1) {
                    LogicVal net_val = (preponed_override && nid < preponed_override->size())
                                       ? (*preponed_override)[nid]
                                       : engine.netlist[nid].value;
                    std::string full_name = engine.netlist[nid].name;
                    auto it_vdm = engine.var_dimensions.find(full_name);
                    if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(scope.empty() ? lookup_vname : (scope + "." + lookup_vname));
                    if (it_vdm == engine.var_dimensions.end()) it_vdm = engine.var_dimensions.find(lookup_vname);

                    int64_t base_low = 0;
                    uint32_t elem_w = 1;
                    if (it_vdm != engine.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                        base_low = it_vdm->second.dimensions[0].low();
                        if (it_vdm->second.dimensions.size() > 1) {
                            uint32_t stride0 = 1;
                            for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                                stride0 *= (uint32_t)it_vdm->second.dimensions[k].size();
                            }
                            elem_w = stride0;
                        } else if (it_vdm->second.dimensions[0].size() > 0 && net_val.width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                            elem_w = (uint32_t)(net_val.width / it_vdm->second.dimensions[0].size());
                        }
                    }

                    int64_t elem_idx = addr;
                    if (base_low > 0 && elem_idx >= base_low) elem_idx -= base_low;
                    if (elem_idx >= 0 && (elem_idx * elem_w) < net_val.width) {
                        LogicVal cur_word = net_val.extract_slice((uint32_t)(elem_idx * elem_w), elem_w);
                        std::string net_scope = scope;
                        if (nid != (size_t)-1) {
                            auto dot = engine.netlist[nid].name.rfind('.');
                            if (dot != std::string::npos) net_scope = engine.netlist[nid].name.substr(0, dot);
                        }
                        std::string type_name = engine.netlist[nid].type_name;
                        if (type_name.empty()) {
                            if (engine.var_to_struct_type.count(full_name)) {
                                type_name = engine.var_to_struct_type.at(full_name);
                            } else if (engine.var_to_struct_type.count(lookup_vname)) {
                                type_name = engine.var_to_struct_type.at(lookup_vname);
                            } else {
                                std::string cur_s = net_scope;
                                while (!cur_s.empty()) {
                                    std::string cand = cur_s + "." + lookup_vname;
                                    if (engine.var_to_struct_type.count(cand)) {
                                        type_name = engine.var_to_struct_type.at(cand);
                                        break;
                                    }
                                    auto dot = cur_s.rfind('.');
                                    if (dot == std::string::npos) break;
                                    cur_s = cur_s.substr(0, dot);
                                }
                            }
                        }
                        std::string first_part = mem_path;
                        auto dp = first_part.find('.');
                        if (dp != std::string::npos) first_part = first_part.substr(0, dp);

                        const PackedStructType* st = find_struct_type_by_member(type_name, first_part, cur_word.width, net_scope);
                        if (!st) st = find_struct_type_by_member(type_name, first_part, cur_word.width, scope);
                        if (!st && !type_name.empty()) {
                            st = find_struct_type(type_name, net_scope);
                            if (!st) st = find_struct_type(type_name, scope);
                        }
                        if (!st) {
                            st = find_struct_type_by_member(type_name, first_part, 0, net_scope);
                            if (!st) st = find_struct_type_by_member(type_name, first_part, 0, scope);
                            if (st && st->total_width > 0 && net_val.width >= st->total_width && (net_val.width % st->total_width == 0)) {
                                elem_w = st->total_width;
                                cur_word = net_val.extract_slice((uint32_t)(elem_idx * elem_w), elem_w);
                            }
                        }
                        if (!st) {
                            for (const auto& pair : engine.struct_types) {
                                if (pair.second.get_member(first_part)) {
                                    if (cur_word.width > 0 && pair.second.total_width == cur_word.width) {
                                        st = &pair.second;
                                        break;
                                    }
                                }
                            }
                        }
                        if (st) {
                            const PackedStructType* cur_st = st;
                            std::string remaining = mem_path;
                            uint32_t m_offset = 0;
                            uint32_t m_width = cur_word.width;
                            bool resolved = false;
                            const StructMember* sm = nullptr;
                            while (!remaining.empty() && cur_st) {
                                std::string part = remaining;
                                std::string next_part = "";
                                auto d_pos = remaining.find('.');
                                if (d_pos != std::string::npos) {
                                    part = remaining.substr(0, d_pos);
                                    next_part = remaining.substr(d_pos + 1);
                                }
                                sm = cur_st->get_member(part);
                                if (!sm) break;
                                m_offset += sm->offset;
                                m_width = sm->width;
                                if (next_part.empty()) {
                                    resolved = true;
                                    break;
                                }
                                std::string nfirst = next_part;
                                auto ndp = nfirst.find('.');
                                if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                                const PackedStructType* nst = find_struct_type(sm->type_name, net_scope);
                                if (!nst) nst = find_struct_type(sm->type_name, scope);
                                if (!nst || (sm->width > 0 && nst->total_width != sm->width)) {
                                    const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, net_scope);
                                    if (!by_m) by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, net_scope);
                                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                                    if (by_m) nst = by_m;
                                }
                                cur_st = nst;
                                remaining = next_part;
                            }
                            if (resolved) {
                                if (member_node->has_member_select) {
                                    if (member_node->is_part_select) {
                                        uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                                        uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                                        uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                                        m_offset += eff_lsb;
                                        m_width = w;
                                    } else {
                                        uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                                        if (sm && sm->elem_width > 1) {
                                            int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                                            if (rel >= 0) {
                                                m_offset += (uint32_t)(rel * sm->elem_width);
                                                m_width = sm->elem_width;
                                            }
                                        } else {
                                            m_offset += (uint32_t)b_idx;
                                            m_width = 1;
                                        }
                                    }
                                }
                                return cur_word.extract_slice(m_offset, m_width);
                            }
                        }
                    }
                }
            }
        }
        std::string var_name = member_node->var_name;
        std::string member_name = member_node->member_name;

        if (member_name == "first" || member_name == "last" || member_name == "next" ||
            member_name == "prev" || member_name == "num" || member_name == "name") {
            const EnumType* et = nullptr;
            std::string type_name = "";
            if (current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && !local->type_name.empty()) {
                        type_name = local->type_name;
                        break;
                    }
                }
            }
            if (type_name.empty() && context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && !local->type_name.empty()) type_name = local->type_name;
            }
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            if (type_name.empty()) {
                if (engine.var_to_enum_type.find(scoped_var) != engine.var_to_enum_type.end()) {
                    type_name = engine.var_to_enum_type.at(scoped_var);
                } else if (engine.var_to_enum_type.find(var_name) != engine.var_to_enum_type.end()) {
                    type_name = engine.var_to_enum_type.at(var_name);
                } else if (engine.net_map.find(scoped_var) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(scoped_var)].type_name;
                } else if (engine.net_map.find(var_name) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(var_name)].type_name;
                }
            }
            if (!type_name.empty()) {
                std::string scoped_type = scope.empty() ? type_name : (scope + "." + type_name);
                if (engine.enum_types.find(scoped_type) != engine.enum_types.end()) {
                    et = &engine.enum_types.at(scoped_type);
                } else if (engine.enum_types.find(type_name) != engine.enum_types.end()) {
                    et = &engine.enum_types.at(type_name);
                }
            }
            if (!et) {
                if (engine.enum_types.find(scoped_var) != engine.enum_types.end()) {
                    et = &engine.enum_types.at(scoped_var);
                } else if (engine.enum_types.find(var_name) != engine.enum_types.end()) {
                    et = &engine.enum_types.at(var_name);
                }
            }
            if (et) {
                if (member_name == "num") {
                    return LogicVal::make_known(32, (uint64_t)et->members.size());
                } else if (member_name == "first") {
                    return et->first();
                } else if (member_name == "last") {
                    return et->last();
                } else {
                    IdentifierNode id_expr(var_name);
                    LogicVal cur_val = eval(&id_expr, scope);
                    if (member_name == "next") return et->next(cur_val, 1);
                    if (member_name == "prev") return et->prev(cur_val, 1);
                    if (member_name == "name") return LogicVal::make_string(et->get_name(cur_val));
                }
            }
        }

        if (member_name == "index") {
            if (context.has_active_frame()) {
                LocalVar* loc = context.lookup_local(var_name + ".index");
                if (!loc) loc = context.lookup_local(var_name + "_index");
                if (!loc) loc = context.lookup_local("index");
                if (loc) return loc->value;
            }
        }

        if (member_name == "pop_front" || member_name == "pop_back") {
            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
            }
            if (!q && var_name.find('.') != std::string::npos) {
                size_t sdot = var_name.rfind('.');
                std::string obj_n = var_name.substr(0, sdot);
                std::string prop_n = var_name.substr(sdot + 1);
                ClassObject* cl_obj = nullptr;
                if (obj_n == "this" || obj_n == "super") {
                    cl_obj = current_this;
                } else {
                    if (context.has_active_frame()) {
                        LocalVar* local = context.lookup_local(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(obj_n);
                            if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(scope, obj_n);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                            cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                }
                if (cl_obj) {
                    if (!cl_obj->has_queue(prop_n) && cl_obj->class_def) {
                        if (const auto* mv = cl_obj->class_def->find_member_var(prop_n)) {
                            if (mv->is_queue) {
                                cl_obj->queues[prop_n] = QueueObject(prop_n, mv->width, mv->is_signed);
                            }
                        }
                    }
                    q = cl_obj->get_queue(prop_n);
                }
            }
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) {
                if (member_name == "pop_front") return q->pop_front();
                else return q->pop_back();
            }
        }

        if (member_name == "size") {
            DynamicArrayObject* da = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                }
            }
            if (!da && current_this && current_this->has_dynamic_array(var_name)) {
                da = current_this->get_dynamic_array(var_name);
            }
            if (!da) da = engine.get_dynamic_array(var_name, scope);
            if (da) return LogicVal::make_known(32, (uint64_t)da->size());

            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
            }
            if (!q && var_name.find('.') != std::string::npos) {
                size_t sdot = var_name.rfind('.');
                std::string obj_n = var_name.substr(0, sdot);
                std::string prop_n = var_name.substr(sdot + 1);
                ClassObject* cl_obj = nullptr;
                if (obj_n == "this" || obj_n == "super") {
                    cl_obj = current_this;
                } else {
                    if (context.has_active_frame()) {
                        LocalVar* local = context.lookup_local(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(obj_n);
                            if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(scope, obj_n);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                            cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                }
                if (cl_obj) {
                    if (!cl_obj->has_queue(prop_n) && cl_obj->class_def) {
                        if (const auto* mv = cl_obj->class_def->find_member_var(prop_n)) {
                            if (mv->is_queue) {
                                cl_obj->queues[prop_n] = QueueObject(prop_n, mv->width, mv->is_signed);
                            }
                        }
                    }
                    q = cl_obj->get_queue(prop_n);
                }
            }
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) return LogicVal::make_known(32, (uint64_t)q->size());

            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) return LogicVal::make_known(32, (uint64_t)assoc->size());
        }
        if (member_name == "num") {
            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) return LogicVal::make_known(32, (uint64_t)assoc->size());
        }
        if (member_name == "delete") {
            DynamicArrayObject* da = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_dynamic_array) da = &local->dyn_array_data;
            }
            if (!da && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_dynamic_array) { da = &local->dyn_array_data; break; }
                }
            }
            if (!da && current_this && current_this->has_dynamic_array(var_name)) {
                da = current_this->get_dynamic_array(var_name);
            }
            if (!da) da = engine.get_dynamic_array(var_name, scope);
            if (da) { da->delete_all(); return LogicVal::make_known(32, 0); }

            QueueObject* q = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_queue) q = &local->queue_data;
            }
            if (!q && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_queue) { q = &local->queue_data; break; }
                }
            }
            if (!q && var_name.find('.') != std::string::npos) {
                size_t sdot = var_name.rfind('.');
                std::string obj_n = var_name.substr(0, sdot);
                std::string prop_n = var_name.substr(sdot + 1);
                ClassObject* cl_obj = nullptr;
                if (obj_n == "this" || obj_n == "super") {
                    cl_obj = current_this;
                } else {
                    if (context.has_active_frame()) {
                        LocalVar* local = context.lookup_local(obj_n);
                        if (local && local->is_class_handle && local->value.aval != 0) cl_obj = engine.get_class_object(local->value.aval).get();
                    }
                    if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
                        for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                            LocalVar* local = it->local_frame.get_var(obj_n);
                            if (local && local->is_class_handle && local->value.aval != 0) { cl_obj = engine.get_class_object(local->value.aval).get(); break; }
                        }
                    }
                    if (!cl_obj) {
                        size_t nid = engine.get_net_id(scope, obj_n);
                        if (nid != (size_t)-1 && engine.netlist[nid].is_class_handle && engine.netlist[nid].value.aval != 0) {
                            cl_obj = engine.get_class_object(engine.netlist[nid].value.aval).get();
                        }
                    }
                }
                if (cl_obj) {
                    if (!cl_obj->has_queue(prop_n) && cl_obj->class_def) {
                        if (const auto* mv = cl_obj->class_def->find_member_var(prop_n)) {
                            if (mv->is_queue) {
                                cl_obj->queues[prop_n] = QueueObject(prop_n, mv->width, mv->is_signed);
                            }
                        }
                    }
                    q = cl_obj->get_queue(prop_n);
                }
            }
            if (!q) q = engine.get_queue(var_name, scope);
            if (q) { q->delete_all(); return LogicVal::make_known(32, 0); }

            AssociativeArrayObject* assoc = nullptr;
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_associative_array) assoc = &local->assoc_array_data;
            }
            if (!assoc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_associative_array) { assoc = &local->assoc_array_data; break; }
                }
            }
            if (!assoc) assoc = engine.get_assoc_array(var_name, scope);
            if (assoc) { assoc->delete_all(); return LogicVal::make_known(32, 0); }
        }

        if (member_name == "sum" || member_name == "product" || member_name == "and" || member_name == "or" || member_name == "xor") {
            std::vector<LogicVal> array_elems;
            uint32_t a_elem_width = 32;
            bool a_is_signed = false;
            if (get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed)) {
                return eval_array_reduction(member_name, array_elems, a_elem_width, a_is_signed, nullptr, "item", scope);
            }
        }

        if (member_name == "min" || member_name == "max" ||
            member_name == "unique" || member_name == "unique_index" ||
            member_name == "find" || member_name == "find_index" ||
            member_name == "find_first" || member_name == "find_last" ||
            member_name == "find_first_index" || member_name == "find_last_index") {
            std::vector<LogicVal> array_elems;
            uint32_t a_elem_width = 32;
            bool a_is_signed = false;
            if (get_array_elements(var_name, scope, array_elems, a_elem_width, a_is_signed)) {
                auto loc_res = eval_array_locator(member_name, array_elems, a_elem_width, a_is_signed, nullptr, "item", scope);
                LogicVal res(a_elem_width, 0, 0);
                res.is_unpacked = true;
                res.unpacked_elements = std::move(loc_res);
                return res;
            }
        }

        std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
        std::string full_sig = scoped_var + "." + member_name;
        if (engine.net_map.find(full_sig) != engine.net_map.end()) {
            size_t nid = engine.net_map.at(full_sig);
            if (preponed_override && nid < preponed_override->size()) {
                return (*preponed_override)[nid];
            }
            return engine.netlist[nid].value;
        }
        std::string direct_sig = var_name + "." + member_name;
        if (engine.net_map.find(direct_sig) != engine.net_map.end()) {
            size_t nid = engine.net_map.at(direct_sig);
            if (preponed_override && nid < preponed_override->size()) {
                return (*preponed_override)[nid];
            }
            return engine.netlist[nid].value;
        }

        size_t iface_nid = engine.get_net_id(scope, var_name + "." + member_name);
        if (iface_nid != (size_t)-1) {
            LogicVal val = (preponed_override && iface_nid < preponed_override->size()) ? (*preponed_override)[iface_nid] : engine.netlist[iface_nid].value;
            if (member_node->has_member_select) {
                if (member_node->is_part_select) {
                    uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                    uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                    uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                    uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                    return val.extract_slice(eff_lsb, w);
                } else {
                    uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                    return val.extract_slice((uint32_t)b_idx, 1);
                }
            }
            return val;
        }

        if (engine.interface_instances.find(scoped_var) != engine.interface_instances.end() ||
            engine.interface_instances.find(var_name) != engine.interface_instances.end()) {
            std::string resolved_path = (engine.interface_instances.find(scoped_var) != engine.interface_instances.end()) ? scoped_var : var_name;
            uint64_t hid = const_cast<Engine&>(engine).get_or_create_vif_handle(resolved_path, member_name);
            return LogicVal(64, hid, 0);
        }

        VirtualInterfaceHandle vif = const_cast<Engine&>(engine).lookup_virtual_interface(var_name, scope, current_this, current_bp);
        if (vif.is_valid_vif) {
            size_t target_net_id = const_cast<Engine&>(engine).resolve_vif_net_id(vif, member_name);
            if (target_net_id != (size_t)-1) {
                return engine.netlist[target_net_id].value;
            }
        }

        if (var_name == "this" || var_name == "super") {
            if (current_this) {
                if (current_this->class_def && current_this->class_def->has_static_member(member_name)) {
                    return engine.get_class_static_var(current_this->class_type_name, member_name);
                }
                if (current_this->has_virtual_interface(member_name)) {
                    return LogicVal(64, current_this->get_virtual_interface(member_name).id, 0);
                }
                return current_this->get_property(member_name);
            }
            return LogicVal::make_x(32);
        }

        ClassObject* cl_obj = nullptr;
        if (context.has_active_frame()) {
            LocalVar* local = context.lookup_local(var_name);
            if (local && local->is_class_handle && local->value.aval != 0) {
                cl_obj = engine.get_class_object(local->value.aval).get();
            }
        }
        if (!cl_obj && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(var_name);
                if (local && local->is_class_handle && local->value.aval != 0) {
                    cl_obj = engine.get_class_object(local->value.aval).get();
                    break;
                }
            }
        }
        if (!cl_obj) {
            size_t cl_nid = engine.get_net_id(scope, var_name);
            if (cl_nid != (size_t)-1 && engine.netlist[cl_nid].is_class_handle && engine.netlist[cl_nid].value.aval != 0) {
                cl_obj = engine.get_class_object(engine.netlist[cl_nid].value.aval).get();
            }
        }
        if (!cl_obj) {
            std::string ctype = "";
            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(var_name);
                if (local && local->is_class_handle) ctype = local->class_type_name;
            }
            if (ctype.empty() && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(var_name);
                    if (local && local->is_class_handle) { ctype = local->class_type_name; break; }
                }
            }
            if (ctype.empty()) {
                size_t cl_nid = engine.get_net_id(scope, var_name);
                if (cl_nid != (size_t)-1 && engine.netlist[cl_nid].is_class_handle) {
                    ctype = engine.get_class_type(var_name, scope);
                }
            }
            if (!ctype.empty()) {
                auto it_cls = engine.class_defs.find(ctype);
                if (it_cls != engine.class_defs.end() && it_cls->second && it_cls->second->has_static_member(member_name)) {
                    return engine.get_class_static_var(ctype, member_name);
                }
                throw std::runtime_error("[CAS ERROR] Null pointer dereferenced: accessing member '" + member_name + "' of null handle '" + var_name + "' (ctype='" + ctype + "') in scope '" + scope + "' per IEEE 1800-2023 section 8.4");
            }
        }
        if (!cl_obj && var_name.find('[') != std::string::npos) {
            auto b_open = var_name.find('[');
            auto b_close = var_name.find(']', b_open);
            if (b_close != std::string::npos) {
                std::string arr_name = var_name.substr(0, b_open);
                int idx = std::stoi(var_name.substr(b_open + 1, b_close - b_open - 1));
                LocalVar* loc = nullptr;
                if (context.has_active_frame()) loc = context.lookup_local(arr_name);
                if (!loc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        loc = it->local_frame.get_var(arr_name);
                        if (loc) break;
                    }
                }
                if (loc) {
                    if (loc->is_unpacked_array) {
                        if (idx >= 0 && idx < (int)loc->unpacked_elements.size()) {
                            cl_obj = engine.get_class_object(loc->unpacked_elements[idx].aval).get();
                        }
                    } else if (loc->is_dynamic_array) {
                        if (idx >= 0 && idx < (int)loc->dyn_array_data.elements.size()) {
                            cl_obj = engine.get_class_object(loc->dyn_array_data.elements[idx].aval).get();
                        }
                    } else if (loc->is_queue) {
                        if (idx >= 0 && idx < (int)loc->queue_data.elements.size()) {
                            cl_obj = engine.get_class_object(loc->queue_data.elements[idx].aval).get();
                        }
                    }
                }
                if (!cl_obj) {
                    size_t dpos = arr_name.find('.');
                    std::string base_net = (dpos != std::string::npos) ? arr_name.substr(0, dpos) : arr_name;
                    std::string sub_mem = (dpos != std::string::npos) ? arr_name.substr(dpos + 1) : "";
                    size_t nid = engine.get_net_id(scope, base_net);
                    if (nid != (size_t)-1 && !sub_mem.empty()) {
                        std::string tname = engine.netlist[nid].type_name;
                        if (tname.empty()) {
                            std::string fn = engine.netlist[nid].name;
                            if (engine.var_to_struct_type.count(fn)) tname = engine.var_to_struct_type.at(fn);
                            else if (engine.var_to_struct_type.count(base_net)) tname = engine.var_to_struct_type.at(base_net);
                        }
                        const PackedStructType* st = nullptr;
                        if (!tname.empty()) {
                            std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                            if (engine.struct_types.count(scoped_t)) st = &engine.struct_types.at(scoped_t);
                            else if (engine.struct_types.count(tname)) st = &engine.struct_types.at(tname);
                        }
                        if (st) {
                            const StructMember* sm = st->get_member(sub_mem);
                            if (sm) {
                                uint32_t prefix_offset = sm->offset;
                                uint32_t elem_w = sm->width;
                                const PackedStructType* elem_st = nullptr;
                                if (!sm->type_name.empty()) {
                                    std::string stn = scope.empty() ? sm->type_name : (scope + "." + sm->type_name);
                                    if (engine.struct_types.count(stn)) elem_st = &engine.struct_types.at(stn);
                                    else if (engine.struct_types.count(sm->type_name)) elem_st = &engine.struct_types.at(sm->type_name);
                                    if (elem_st && elem_st->total_width > 0) elem_w = elem_st->total_width;
                                }
                                uint32_t eff_offset = prefix_offset + (uint32_t)(idx * elem_w);
                                uint32_t eff_width = elem_w;
                                if (elem_st) {
                                    const StructMember* inner_sm = elem_st->get_member(member_name);
                                    if (inner_sm) {
                                        eff_offset += inner_sm->offset;
                                        eff_width = inner_sm->width;
                                    }
                                }
                                return engine.netlist[nid].value.extract_slice(eff_offset, eff_width);
                            }
                        }
                    }
                }
            }
        }
        if (!cl_obj && var_name.find('.') != std::string::npos) {
            size_t last_dot = var_name.rfind('.');
            std::string base_path = var_name.substr(0, last_dot);
            std::string prop = var_name.substr(last_dot + 1);
            MemberAccessNode sub_man(base_path, prop);
            LogicVal handle_val = eval(&sub_man, scope);
            if (!handle_val.is_unknown() && handle_val.aval != 0) {
                cl_obj = engine.get_class_object(handle_val.aval).get();
            }
        }
        if (cl_obj) {
            if (cl_obj->class_def && cl_obj->class_def->has_static_member(member_name)) {
                return engine.get_class_static_var(cl_obj->class_type_name, member_name);
            }
            return cl_obj->get_property(member_name);
        }

        size_t cb_id = engine.get_clocking_block_id(var_name, scope);
        if (cb_id != (size_t)-1) {
            const auto& cb = engine.clocking_blocks[cb_id];
            auto it = cb.signals.find(member_name);
            if (it != cb.signals.end()) {
                if (it->second.direction == "input" || it->second.direction == "inout") {
                    return it->second.sampled_value;
                }
                if (it->second.net_id < engine.netlist.size()) {
                    return engine.netlist[it->second.net_id].value;
                }
            }
        }

        std::string full_hier = var_name + "." + member_name;
        {
            std::string cur_s = scope;
            while (true) {
                std::string check_key = cur_s.empty() ? full_hier : (cur_s + "." + full_hier);
                if (engine.param_val_map.count(check_key)) {
                    return engine.param_val_map.at(check_key);
                }
                if (engine.param_map.count(check_key)) {
                    return LogicVal::make_known(32, engine.param_map.at(check_key));
                }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
        }
        size_t nid = engine.get_net_id(scope, full_hier);
        if (nid != (size_t)-1) {
            return engine.netlist[nid].value;
        }

        // Handle nested struct member access like "axi_ariane_req.ar.addr" or "zetraa_dut.axi_ariane_req.ar.addr"
        std::string walk_member = member_name;
        LogicVal var_val;
        bool have_base_val = false;
        std::string base_var_name = var_name;
        std::string type_name = "";

        if (var_name.find('.') != std::string::npos) {
            size_t base_nid = engine.get_net_id(scope, var_name);
            if (base_nid == (size_t)-1) {
                std::string probe = var_name;
                while (true) {
                    auto dpos = probe.rfind('.');
                    if (dpos == std::string::npos) break;
                    probe = probe.substr(0, dpos);
                    size_t cand_nid = engine.get_net_id(scope, probe);
                    if (cand_nid != (size_t)-1) {
                        base_nid = cand_nid;
                        base_var_name = probe;
                        walk_member = full_hier.substr(probe.size() + 1);
                        break;
                    }
                }
            }
            if (base_nid != (size_t)-1) {
                var_val = engine.netlist[base_nid].value;
                type_name = engine.netlist[base_nid].type_name;
                have_base_val = true;
            }
        }

        if (!have_base_val) {
            IdentifierNode id_expr(var_name);
            var_val = eval(&id_expr, scope);
        }

        if (type_name.empty() && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* local = it->local_frame.get_var(base_var_name);
                if (local && !local->type_name.empty()) {
                    type_name = local->type_name;
                    break;
                }
            }
        }
        if (type_name.empty() && context.has_active_frame()) {
            LocalVar* local = context.lookup_local(base_var_name);
            if (local && !local->type_name.empty()) type_name = local->type_name;
        }
        if (type_name.empty()) {
            std::string cur_s = scope;
            while (true) {
                std::string s = cur_s.empty() ? base_var_name : (cur_s + "." + base_var_name);
                if (engine.var_to_struct_type.count(s)) {
                    type_name = engine.var_to_struct_type.at(s);
                    break;
                }
                if (cur_s.empty()) break;
                auto dot = cur_s.rfind('.');
                if (dot == std::string::npos) cur_s = "";
                else cur_s = cur_s.substr(0, dot);
            }
            if (type_name.empty()) {
                std::string base_scoped = scope.empty() ? base_var_name : (scope + "." + base_var_name);
                if (engine.net_map.find(base_scoped) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(base_scoped)].type_name;
                } else if (engine.net_map.find(base_var_name) != engine.net_map.end()) {
                    type_name = engine.netlist[engine.net_map.at(base_var_name)].type_name;
                }
            }
        }

        std::string first_mem = walk_member;
        auto first_dot = walk_member.find('.');
        if (first_dot != std::string::npos) first_mem = walk_member.substr(0, first_dot);

        const PackedStructType* st = find_struct_type_by_member(type_name, first_mem, var_val.width, scope);
        if (!st && !scoped_var.empty() && base_var_name == var_name) {
            st = find_struct_type_by_member(scoped_var, first_mem, var_val.width, scope);
        }
        if (!st && !base_var_name.empty()) {
            st = find_struct_type_by_member(base_var_name, first_mem, var_val.width, scope);
        }

        if (st) {
            std::string pkg_prefix = "";
            auto pkg_col = type_name.find("::");
            if (pkg_col != std::string::npos) {
                pkg_prefix = type_name.substr(0, pkg_col + 2);
            }
            const PackedStructType* cur_st = st;
            std::string remaining = walk_member;
            uint32_t m_offset = 0;
            uint32_t m_width = var_val.width;
            bool resolved = false;
            const StructMember* sm = nullptr;
            while (!remaining.empty() && cur_st) {
                std::string part = remaining;
                std::string next_part = "";
                auto d_pos = remaining.find('.');
                if (d_pos != std::string::npos) {
                    part = remaining.substr(0, d_pos);
                    next_part = remaining.substr(d_pos + 1);
                }
                if (cur_st->is_tagged && cur_st->tag_bits > 0) {
                    LogicVal current_tag = var_val.extract_slice(cur_st->payload_width, cur_st->tag_bits);
                    int expected_idx = cur_st->get_member_index(part);
                    if ((int)current_tag.aval != expected_idx) {
                        throw std::runtime_error("Member access of tagged union when tag is not active: '" + part + "' per IEEE 1800-2023 11.9");
                    }
                }
                sm = cur_st->get_member(part);
                if (!sm) break;
                m_offset += sm->offset;
                m_width = sm->width;
                if (next_part.empty()) {
                    resolved = true;
                    break;
                }
                const PackedStructType* next_st = nullptr;
                if (!pkg_prefix.empty() && sm->type_name.find("::") == std::string::npos) {
                    next_st = find_struct_type(pkg_prefix + sm->type_name, scope);
                }
                if (!next_st || (sm->width > 0 && next_st->total_width != sm->width)) {
                    next_st = find_struct_type(sm->type_name, scope);
                }
                if (!next_st || (sm->width > 0 && next_st->total_width != sm->width)) {
                    std::string nfirst = next_part;
                    auto ndp = nfirst.find('.');
                    if (ndp != std::string::npos) nfirst = nfirst.substr(0, ndp);
                    const PackedStructType* by_m = find_struct_type_by_member(sm->type_name, nfirst, sm->width, scope);
                    if (!by_m) by_m = find_struct_type_by_member("", nfirst, sm->width, scope);
                    if (by_m) next_st = by_m;
                }
                cur_st = next_st;
                remaining = next_part;
            }
            if (resolved && sm) {
                if (member_node->has_member_select) {
                    if (member_node->is_part_select) {
                        uint64_t msb = eval(member_node->member_msb_expr.get(), scope).aval;
                        uint64_t lsb = eval(member_node->member_lsb_expr.get(), scope).aval;
                        uint32_t eff_lsb = (uint32_t)std::min(msb, lsb);
                        uint32_t w = (msb >= lsb) ? (uint32_t)(msb - lsb + 1) : (uint32_t)(lsb - msb + 1);
                        m_offset += eff_lsb;
                        m_width = w;
                    } else {
                        uint64_t b_idx = eval(member_node->member_msb_expr.get(), scope).aval;
                        if (sm && sm->elem_width > 1) {
                            int64_t rel = (sm->msb >= sm->lsb) ? ((int64_t)b_idx - sm->lsb) : (sm->lsb - (int64_t)b_idx);
                            if (rel >= 0) {
                                m_offset += (uint32_t)(rel * sm->elem_width);
                                m_width = sm->elem_width;
                            }
                        } else {
                            m_offset += (uint32_t)b_idx;
                            m_width = 1;
                        }
                    }
                }
                if (sm->width == 0) {
                    return LogicVal(0, 0, 0);
                }
                return var_val.extract_slice(m_offset, m_width);
            }
        }

        // Upward scope search in param_val_map and param_map
        std::string cur_s = scope;
        while (!cur_s.empty()) {
            std::string scoped_id = cur_s + "." + var_name + "." + member_name;
            if (engine.param_val_map.count(scoped_id)) {
                return engine.param_val_map.at(scoped_id);
            }
            if (engine.param_map.count(scoped_id)) {
                return LogicVal::make_known(32, engine.param_map.at(scoped_id));
            }
            auto dot = cur_s.rfind('.');
            if (dot == std::string::npos) cur_s = "";
            else cur_s = cur_s.substr(0, dot);
        }
        std::string plain_id = var_name + "." + member_name;
        if (engine.param_val_map.count(plain_id)) {
            return engine.param_val_map.at(plain_id);
        }
        if (engine.param_map.count(plain_id)) {
            return LogicVal::make_known(32, engine.param_map.at(plain_id));
        }
        if (engine.param_val_map.count(member_name)) {
            return engine.param_val_map.at(member_name);
        }
        if (engine.param_map.count(member_name)) {
            return LogicVal::make_known(32, engine.param_map.at(member_name));
        }
        if (Lexer::global_defines.count("RV_" + member_name)) {
            try {
                uint64_t v = std::stoull(Lexer::global_defines.at("RV_" + member_name), nullptr, 0);
                return LogicVal::make_known(32, v);
            } catch (...) {}
        }
        if (Lexer::global_defines.count(member_name)) {
            try {
                uint64_t v = std::stoull(Lexer::global_defines.at(member_name), nullptr, 0);
                return LogicVal::make_known(32, v);
            } catch (...) {}
        }

        return LogicVal::make_x(1);
    }

    if (auto fn_call = dynamic_cast<FunctionCallNode*>(expr)) {
        if (!fn_call->func_name.empty() && fn_call->func_name[0] == '$') {
            VpiSystfImpl* systf = VpiRuntime::find_systf(fn_call->func_name);
            if (systf && systf->data.calltf) {
                int res = systf->data.calltf(systf->data.user_data);
                return LogicVal::make_known(32, static_cast<uint64_t>(res));
            }
        }
        if (fn_call->func_name == "$time" || fn_call->func_name == "$realtime") {
            uint64_t unit_fs = 0;
            if (!current_class_def && current_bp && !current_bp->call_stack.empty() && current_bp->call_stack.back().task_node) {
                TaskNode* tn = current_bp->call_stack.back().task_node;
                if (!tn->scope.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->scope);
                else if (!tn->name.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->name);
            }
            if (unit_fs == 0) {
                unit_fs = (!current_class_def && current_bp && current_bp->cached_time_unit_fs > 0)
                    ? current_bp->cached_time_unit_fs
                    : engine.get_scope_timeunit_fs(scope);
            }
            if (unit_fs == 0) unit_fs = 1;
            uint64_t prec_fs = engine.global_prec_fs > 0 ? engine.global_prec_fs : 1000000ULL;
            uint64_t sim_fs = engine.get_sim_time() * prec_fs;
            if (fn_call->func_name == "$realtime") {
                return LogicVal::make_real((double)sim_fs / (double)unit_fs);
            }
            return LogicVal::make_known(64, sim_fs / unit_fs);
        }
        if (fn_call->func_name == "$stime") {
            return LogicVal::make_known(32, (uint32_t)engine.get_sim_time());
        }
        if (fn_call->func_name == "$random") {
            static uint32_t rng_state = 0x12345678;
            if (!fn_call->args.empty()) {
                LogicVal sval = eval(fn_call->args[0].get(), scope);
                if (!sval.is_unknown()) rng_state = (uint32_t)sval.aval;
            }
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, true);
        }
        if (fn_call->func_name == "$urandom") {
            static uint32_t rng_state = 0x87654321;
            if (!fn_call->args.empty()) {
                LogicVal sval = eval(fn_call->args[0].get(), scope);
                if (!sval.is_unknown()) rng_state = (uint32_t)sval.aval;
            }
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, false);
        }
        if (fn_call->func_name == "$urandom_range") {
            static uint32_t rng_state = 0xfeedbeef;
            uint32_t max_val = 0;
            uint32_t min_val = 0;
            if (!fn_call->args.empty()) {
                max_val = (uint32_t)eval(fn_call->args[0].get(), scope).aval;
                if (fn_call->args.size() > 1) {
                    min_val = (uint32_t)eval(fn_call->args[1].get(), scope).aval;
                }
            }
            if (min_val > max_val) std::swap(min_val, max_val);
            rng_state = rng_state * 1103515245 + 12345;
            uint32_t range = (max_val - min_val + 1);
            uint32_t res = range ? (min_val + (rng_state % range)) : min_val;
            return LogicVal::make_known(32, (uint64_t)res, false);
        }
        if (fn_call->func_name == "$unsigned") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal v = eval(fn_call->args[0].get(), scope);
            v.is_signed = false;
            return v;
        }
        if (fn_call->func_name == "$signed") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal v = eval(fn_call->args[0].get(), scope);
            v.is_signed = true;
            return v;
        }
        if (fn_call->func_name == "$sformatf") {
            if (fn_call->args.empty()) {
                return LogicVal::make_string("");
            }
            LogicVal fmt_val = eval(fn_call->args[0].get(), scope);
            std::string fmt_str = fmt_val.is_string ? fmt_val.str_val : "";
            std::stringstream ss;
            size_t arg_idx = 1;
            size_t fmt_len = fmt_str.size();
            for (size_t i = 0; i < fmt_len; ++i) {
                if (fmt_str[i] == '%' && i + 1 < fmt_len) {
                    ++i;
                    if (fmt_str[i] == '%') {
                        ss << '%';
                        continue;
                    }
                    bool pad_zero = false;
                    int width = 0;
                    if (fmt_str[i] == '0') {
                        pad_zero = true;
                        ++i;
                    }
                    while (i < fmt_len && std::isdigit((unsigned char)fmt_str[i])) {
                        width = width * 10 + (fmt_str[i] - '0');
                        ++i;
                    }
                    char spec = (i < fmt_len) ? fmt_str[i] : ' ';
                    if (spec == 'm') {
                        ss << scope;
                        continue;
                    }

                    if (arg_idx < fn_call->args.size()) {
                        LogicVal val = eval(fn_call->args[arg_idx++].get(), scope);
                        if (spec == 'c') {
                            char ch = static_cast<char>(val.aval & 0xFF);
                            ss << ch;
                        } else if (spec == 's') {
                            ss << val.to_ascii_string();
                        } else if (val.is_unknown() && (spec == 'd' || spec == 't')) {
                            ss << "x";
                        } else if (spec == 'd' || spec == 't') {
                            if (val.is_real) {
                                ss << (int64_t)std::llround(val.real_val);
                            } else if (val.is_signed) {
                                ss << val.to_signed();
                            } else {
                                if (val.width <= 64) ss << val.aval;
                                else ss << val.to_dec_string();
                            }
                        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                            ss << val.to_real();
                        } else if (spec == 'b') {
                            ss << val.to_bin_string();
                        } else if (spec == 'h' || spec == 'x') {
                            std::string hx = val.to_hex_string(true);
                            if (pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = "0" + hx;
                            }
                            ss << hx;
                        } else {
                            ss << val.aval;
                        }
                    }
                } else {
                    ss << fmt_str[i];
                }
            }
            return LogicVal::make_string(ss.str());
        }
        if (fn_call->func_name == "$rtoi") {
            if (!fn_call->args.empty()) {
                LogicVal arg_val = eval(fn_call->args[0].get(), scope);
                int64_t ival = 0;
                if (arg_val.is_real) {
                    ival = static_cast<int64_t>(arg_val.real_val);
                } else {
                    ival = static_cast<int64_t>(arg_val.aval);
                }
                return LogicVal::make_known(32, static_cast<uint64_t>(ival));
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$isunbounded") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $isunbounded requires exactly one argument per IEEE 1800-2023 section 20.6");
            }
            auto* arg = fn_call->args[0].get();
            bool is_unb = false;
            if (auto id = dynamic_cast<IdentifierNode*>(arg)) {
                if (id->name == "$" || id->name == "__CAS_QUEUE_DOLLAR__") {
                    is_unb = true;
                } else if (engine.unbounded_params.count(id->name) || engine.unbounded_params.count(scope + "." + id->name)) {
                    is_unb = true;
                }
            }
            return LogicVal::make_known(32, is_unb ? 1ULL : 0ULL);
        }
        if (fn_call->func_name == "$shortrealtobits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $shortrealtobits requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            float f = arg_val.is_real ? static_cast<float>(arg_val.real_val) : static_cast<float>(arg_val.aval);
            uint32_t bits = 0;
            std::memcpy(&bits, &f, sizeof(float));
            return LogicVal::make_known(32, static_cast<uint64_t>(bits));
        }
        if (fn_call->func_name == "$bitstoshortreal") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bitstoshortreal requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            uint32_t bits = static_cast<uint32_t>(arg_val.aval & 0xFFFFFFFFULL);
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof(float));
            return LogicVal::make_real(static_cast<double>(f));
        }
        if (fn_call->func_name == "$realtobits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $realtobits requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : static_cast<double>(arg_val.aval);
            uint64_t bits = 0;
            std::memcpy(&bits, &d, sizeof(double));
            return LogicVal::make_known(64, bits);
        }
        if (fn_call->func_name == "$bitstoreal") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bitstoreal requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            uint64_t bits = arg_val.aval;
            double d = 0.0;
            std::memcpy(&d, &bits, sizeof(double));
            return LogicVal::make_real(d);
        }
        if (fn_call->func_name == "$itor") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $itor requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(d);
        }
        if (fn_call->func_name == "$ceil") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $ceil requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::ceil(d));
        }
        if (fn_call->func_name == "$floor") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $floor requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::floor(d));
        }
        if (fn_call->func_name == "$exp") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $exp requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::exp(d));
        }
        if (fn_call->func_name == "$ln") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $ln requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::log(d));
        }
        if (fn_call->func_name == "$log10") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $log10 requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::log10(d));
        }
        if (fn_call->func_name == "$pow") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $pow requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double x = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double y = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::pow(x, y));
        }
        if (fn_call->func_name == "$sqrt") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $sqrt requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::sqrt(d));
        }
        if (fn_call->func_name == "$sin") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $sin requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::sin(d));
        }
        if (fn_call->func_name == "$cos") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $cos requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::cos(d));
        }
        if (fn_call->func_name == "$tan") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $tan requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::tan(d));
        }
        if (fn_call->func_name == "$asin") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $asin requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::asin(d));
        }
        if (fn_call->func_name == "$acos") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $acos requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::acos(d));
        }
        if (fn_call->func_name == "$atan") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $atan requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::atan(d));
        }
        if (fn_call->func_name == "$atan2") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $atan2 requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double y = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double x = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::atan2(y, x));
        }
        if (fn_call->func_name == "$hypot") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $hypot requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double x = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double y = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::hypot(x, y));
        }
        if (fn_call->func_name == "$bits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bits requires exactly one argument per IEEE 1800-2023 section 20.6.1");
            }
            auto* arg = fn_call->args[0].get();
            if (auto id = dynamic_cast<IdentifierNode*>(arg)) {
                std::string name = id->name;
                if (name == "bit" || name == "logic" || name == "reg") return LogicVal::make_known(32, 1);
                if (name == "byte") return LogicVal::make_known(32, 8);
                if (name == "shortint") return LogicVal::make_known(32, 16);
                if (name == "int" || name == "integer") return LogicVal::make_known(32, 32);
                if (name == "longint" || name == "time") return LogicVal::make_known(32, 64);

                std::string cur_s = scope;
                while (!cur_s.empty()) {
                    std::string cand = cur_s + "." + name;
                    auto it_e = engine.enum_types.find(cand);
                    if (it_e != engine.enum_types.end()) return LogicVal::make_known(32, it_e->second.width);
                    auto it_s = engine.struct_types.find(cand);
                    if (it_s != engine.struct_types.end()) return LogicVal::make_known(32, it_s->second.total_width);
                    auto it_sim = engine.simple_types.find(cand);
                    if (it_sim != engine.simple_types.end()) return LogicVal::make_known(32, it_sim->second.width);
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                }
                auto it_e = engine.enum_types.find(name);
                if (it_e != engine.enum_types.end()) return LogicVal::make_known(32, it_e->second.width);
                auto it_s = engine.struct_types.find(name);
                if (it_s != engine.struct_types.end()) return LogicVal::make_known(32, it_s->second.total_width);
                auto it_sim = engine.simple_types.find(name);
                if (it_sim != engine.simple_types.end()) return LogicVal::make_known(32, it_sim->second.width);

                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(name);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint64_t total = 1;
                    for (const auto& d : tmeta->dimensions) total *= (uint64_t)d.size();
                    if (total > 0) return LogicVal::make_known(32, total);
                }
                for (const auto& kv : Parser::global_packages) {
                    auto sit = kv.second->struct_typedefs.find(name);
                    if (sit != kv.second->struct_typedefs.end()) {
                        return LogicVal::make_known(32, sit->second->total_width);
                    }
                    std::string qname = kv.first + "::" + name;
                    const VariableDimMetadata* qmeta = Parser::find_type_dim_metadata(qname);
                    if (qmeta && !qmeta->dimensions.empty()) {
                        uint64_t total = 1;
                        for (const auto& d : qmeta->dimensions) total *= (uint64_t)d.size();
                        if (total > 0) return LogicVal::make_known(32, total);
                    }
                }
            } else if (auto sma = dynamic_cast<StaticMemberAccessNode*>(arg)) {
                std::string qname = sma->class_type_name + "::" + sma->member_name;
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(qname);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint64_t total = 1;
                    for (const auto& d : tmeta->dimensions) total *= (uint64_t)d.size();
                    if (total > 0) return LogicVal::make_known(32, total);
                }
                if (engine.net_map.count(qname)) {
                    return LogicVal::make_known(32, engine.netlist[engine.net_map.at(qname)].width);
                }
                if (engine.struct_types.count(qname)) {
                    return LogicVal::make_known(32, engine.struct_types.at(qname).total_width);
                }
                if (engine.simple_types.count(qname)) {
                    return LogicVal::make_known(32, engine.simple_types.at(qname).width);
                }
                if (engine.enum_types.count(qname)) {
                    return LogicVal::make_known(32, engine.enum_types.at(qname).width);
                }
                if (engine.param_val_map.count(qname)) {
                    return LogicVal::make_known(32, engine.param_val_map.at(qname).width);
                }
                auto pit = Parser::global_packages.find(sma->class_type_name);
                if (pit != Parser::global_packages.end()) {
                    auto sit = pit->second->struct_typedefs.find(sma->member_name);
                    if (sit != pit->second->struct_typedefs.end()) {
                        return LogicVal::make_known(32, sit->second->total_width);
                    }
                }
            } else if (auto cat = dynamic_cast<ConcatNode*>(arg)) {
                uint64_t total = 0;
                for (auto& elem : cat->elements) {
                    LogicVal el_val = eval(elem.get(), scope);
                    total += el_val.width;
                }
                return LogicVal::make_known(32, total);
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            return LogicVal::make_known(32, static_cast<uint64_t>(arg_val.width));
        }
        if (fn_call->func_name == "$fopen") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fn_val = eval(fn_call->args[0].get(), scope);
            std::string filename = fn_val.is_string ? fn_val.str_val : "";
            std::string mode = "w";
            if (fn_call->args.size() > 1) {
                LogicVal m_val = eval(fn_call->args[1].get(), scope);
                if (m_val.is_string) mode = m_val.str_val;
            }
            if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) {
                std::filesystem::path p(filename);
                if (p.has_parent_path()) {
                    std::error_code ec;
                    std::filesystem::create_directories(p.parent_path(), ec);
                }
            }
            int fd = const_cast<Engine&>(engine).next_file_descriptor++;
            FILE* fp = std::fopen(filename.c_str(), mode.c_str());
            auto strm = std::make_shared<std::ofstream>();
            if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) {
                std::ios_base::openmode om = std::ios::out;
                if (mode.find('w') != std::string::npos) om |= std::ios::trunc;
                if (mode.find('a') != std::string::npos) om |= std::ios::app;
                if (mode.find('b') != std::string::npos) om |= std::ios::binary;
                strm->open(filename, om);
            }
            const_cast<Engine&>(engine).open_files[fd] = {strm, filename, fp};
            if (strm->is_open()) {
                AsyncTraceBuffer::instance().register_fd(fd, strm);
            }
            return LogicVal::make_known(32, static_cast<uint64_t>(fd));
        }
        if (fn_call->func_name == "$fclose") {
            if (!fn_call->args.empty()) {
                LogicVal fd_val = eval(fn_call->args[0].get(), scope);
                int fd = (int)fd_val.aval;
                AsyncTraceBuffer::instance().unregister_fd(fd);
                auto it = const_cast<Engine&>(engine).open_files.find(fd);
                if (it != const_cast<Engine&>(engine).open_files.end()) {
                    if (it->second.fp) {
                        std::fclose(it->second.fp);
                        it->second.fp = nullptr;
                    }
                    if (it->second.stream) it->second.stream->close();
                    const_cast<Engine&>(engine).open_files.erase(it);
                }
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$feof") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int eof = std::feof(it->second.fp) ? 1 : 0;
                return LogicVal::make_known(32, (uint64_t)eof);
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$ferror") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            int err = 0;
            std::string err_msg = "";
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                err = std::ferror(it->second.fp);
                if (err != 0) {
                    char* msg = std::strerror(errno);
                    if (msg) err_msg = msg;
                }
            }
            if (fn_call->args.size() > 1) {
                if (auto id = dynamic_cast<IdentifierNode*>(fn_call->args[1].get())) {
                    LogicVal sval = LogicVal::make_string(err_msg);
                    if (context.has_active_frame()) {
                        if (LocalVar* lv = context.lookup_local(id->name)) {
                            lv->value = sval;
                        } else {
                            size_t nid = engine.get_net_id(scope, id->name);
                            if (nid != (size_t)-1) const_cast<Engine&>(engine).netlist[nid].set(sval);
                        }
                    } else {
                        size_t nid = engine.get_net_id(scope, id->name);
                        if (nid != (size_t)-1) const_cast<Engine&>(engine).netlist[nid].set(sval);
                    }
                }
            }
            return LogicVal::make_known(32, (uint64_t)err, true);
        }
        if (fn_call->func_name == "$ftell") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                long pos = std::ftell(it->second.fp);
                return LogicVal::make_known(32, (uint64_t)pos, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$fseek") {
            if (fn_call->args.size() < 3) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            LogicVal off_val = eval(fn_call->args[1].get(), scope);
            LogicVal op_val = eval(fn_call->args[2].get(), scope);
            int fd = (int)fd_val.aval;
            long offset = (long)off_val.to_signed();
            int op_arg = (int)op_val.aval;
            int op = SEEK_SET;
            if (op_arg == 1) op = SEEK_CUR;
            else if (op_arg == 2) op = SEEK_END;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int res = std::fseek(it->second.fp, offset, op);
                return LogicVal::make_known(32, (uint64_t)res, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$rewind") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                std::rewind(it->second.fp);
                return LogicVal::make_known(32, 0);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$ungetc") {
            if (fn_call->args.size() < 2) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal c_val = eval(fn_call->args[0].get(), scope);
            LogicVal fd_val = eval(fn_call->args[1].get(), scope);
            int ch = (int)c_val.aval;
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int res = std::ungetc(ch, it->second.fp);
                int sv_res = (res == EOF) ? -1 : 0;
                return LogicVal::make_known(32, (uint64_t)sv_res, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$fgetc") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int ch = std::fgetc(it->second.fp);
                if (ch == EOF) return LogicVal::make_known(32, (uint64_t)-1LL, true);
                return LogicVal::make_known(32, (uint64_t)(unsigned char)ch);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$sscanf") {
            int matched = eval_sscanf(fn_call->args, scope);
            return LogicVal::make_known(32, (uint64_t)matched, true);
        }
        if (fn_call->func_name == "$fscanf") {
            int matched = eval_fscanf(fn_call->args, scope);
            return LogicVal::make_known(32, (uint64_t)matched, true);
        }
        if (fn_call->func_name == "$value$plusargs") {
            if (fn_call->args.size() < 2) return LogicVal::make_known(32, 0);
            LogicVal user_fmt_val = eval(fn_call->args[0].get(), scope);
            std::string user_fmt = user_fmt_val.is_string ? user_fmt_val.str_val : "";
            size_t eq_pos = user_fmt.find('=');
            std::string prefix = (eq_pos != std::string::npos) ? user_fmt.substr(0, eq_pos + 1) : user_fmt;
            std::string fmt_spec = (eq_pos != std::string::npos) ? user_fmt.substr(eq_pos + 1) : "";
            for (const auto& pa : engine.plusargs) {
                std::string stripped_pa = (pa.front() == '+') ? pa.substr(1) : pa;
                if (stripped_pa.rfind(prefix, 0) == 0) {
                    std::string val_str = stripped_pa.substr(prefix.size());
                    if (fmt_spec.find('s') != std::string::npos) {
                        LogicVal sval = LogicVal::make_string(val_str);
                        writeback_lvalue(fn_call->args[1].get(), sval, scope);
                        return LogicVal::make_known(32, 1);
                    }
                    uint64_t num_val = 0;
                    if (fmt_spec.find('b') != std::string::npos) num_val = std::strtoull(val_str.c_str(), nullptr, 2);
                    else if (fmt_spec.find('h') != std::string::npos || fmt_spec.find('x') != std::string::npos) num_val = std::strtoull(val_str.c_str(), nullptr, 16);
                    else num_val = std::strtoull(val_str.c_str(), nullptr, 10);
                    LogicVal nval = LogicVal::make_known(64, num_val);
                    writeback_lvalue(fn_call->args[1].get(), nval, scope);
                    return LogicVal::make_known(32, 1);
                }
            }
            return LogicVal::make_known(32, 0);
        }
        std::string scoped_fn = scope.empty() ? fn_call->func_name : (scope + "." + fn_call->func_name);
        DpiImportNode* dpi_node = nullptr;
        if (engine.dpi_import_map.find(scoped_fn) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(scoped_fn);
        } else if (engine.dpi_import_map.find(fn_call->func_name) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(fn_call->func_name);
        }
        if (dpi_node) {
            return eval_dpi_call(dpi_node, fn_call->args, scope);
        }

        FunctionNode* target_fn = nullptr;
        std::string target_fn_name = "";
        if (current_bp) {
            for (const auto& kv : current_bp->active_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
            if (!target_fn) {
                for (const auto& pkg : current_bp->active_wildcard_imports) {
                    std::string qname = pkg + "::" + fn_call->func_name;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
        }
        if (!target_fn) {
            if (fn_call->func_name.rfind("$unit::", 0) == 0) {
                std::string uq = fn_call->func_name.substr(7);
                size_t cu_id = 0;
                if (current_this && current_this->class_def) {
                    cu_id = current_this->class_def->compilation_unit_id;
                } else if (engine.scope_cu_id.count(scope)) {
                    cu_id = engine.scope_cu_id.at(scope);
                }
                std::string cu_prefix = "$unit_" + std::to_string(cu_id);
                if (engine.function_map.count(cu_prefix + "::" + uq)) {
                    target_fn = engine.function_map.at(cu_prefix + "::" + uq);
                    target_fn_name = cu_prefix + "::" + uq;
                }
            } else if (engine.function_map.find(scoped_fn) != engine.function_map.end()) {
                target_fn = engine.function_map.at(scoped_fn);
                target_fn_name = scoped_fn;
            } else {
                size_t cu_id = 0;
                if (current_this && current_this->class_def) {
                    cu_id = current_this->class_def->compilation_unit_id;
                } else if (engine.scope_cu_id.count(scope)) {
                    cu_id = engine.scope_cu_id.at(scope);
                }
                std::string cu_prefix = "$unit_" + std::to_string(cu_id);
                if (engine.function_map.count(cu_prefix + "::" + fn_call->func_name)) {
                    target_fn = engine.function_map.at(cu_prefix + "::" + fn_call->func_name);
                    target_fn_name = cu_prefix + "::" + fn_call->func_name;
                } else if (fn_call->func_name.find('.') == std::string::npos) {
                    std::string up_s = scope;
                    while (up_s.find('.') != std::string::npos) {
                        up_s = up_s.substr(0, up_s.rfind('.'));
                        std::string up_fname = up_s + "." + fn_call->func_name;
                        if (engine.function_map.count(up_fname)) {
                            target_fn = engine.function_map.at(up_fname);
                            target_fn_name = up_fname;
                            break;
                        }
                    }
                }
                if (!target_fn && engine.function_map.find(fn_call->func_name) != engine.function_map.end()) {
                    target_fn = engine.function_map.at(fn_call->func_name);
                    target_fn_name = fn_call->func_name;
                }
            }
        }
        if (!target_fn && current_bp) {
            for (const auto& kv : current_bp->module_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
            if (!target_fn) {
                for (const auto& pkg : current_bp->module_wildcard_imports) {
                    std::string qname = pkg + "::" + fn_call->func_name;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
        }

        if (!target_fn && current_this && current_this->class_def) {
            FunctionNode* mfn = current_this->class_def->dispatch_function(fn_call->func_name);
            if (mfn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : fn_call->args) {
                    arg_vals.push_back(eval(a.get(), scope));
                }
                LogicVal res;
                if (eval_class_method(current_this, mfn, arg_vals, res)) {
                    return res;
                }
            }
        }

        if (target_fn) {
            const size_t num_formals = target_fn->inputs.size();
            struct ArgBinding {
                ExpressionNode* actual_expr = nullptr;
                bool is_passed = false;
            };
            std::vector<ArgBinding> bindings(num_formals);

            for (size_t i = 0; i < fn_call->args.size(); ++i) {
                bool is_named = (i < fn_call->arg_names.size() && !fn_call->arg_names[i].empty());
                if (!is_named) {
                    if (i >= num_formals) {
                        throw std::runtime_error("[CAS-DTINPCIL] Too many positional arguments in subroutine call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5");
                    }
                    bindings[i].is_passed = true;
                    bindings[i].actual_expr = fn_call->args[i].get();
                } else {
                    const std::string& port_name = fn_call->arg_names[i];
                    int formal_idx = -1;
                    for (size_t k = 0; k < num_formals; ++k) {
                        if (target_fn->inputs[k].name == port_name) {
                            formal_idx = (int)k;
                            break;
                        }
                    }
                    if (formal_idx == -1) {
                        throw std::runtime_error("[CAS-DTINPCIL] Unrecognized formal argument name '" + port_name + "' in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    if (bindings[formal_idx].is_passed) {
                        throw std::runtime_error("[CAS-DTINPCIL] Duplicate binding for formal argument '" + port_name + "' in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    bindings[formal_idx].is_passed = true;
                    bindings[formal_idx].actual_expr = fn_call->args[i].get();
                }
            }

            std::vector<LogicVal> evaluated_args(num_formals);
            std::vector<ExpressionNode*> caller_nodes(num_formals, nullptr);
            for (size_t j = 0; j < num_formals; ++j) {
                const auto& in_p = target_fn->inputs[j];
                ExpressionNode* val_expr = nullptr;
                if (bindings[j].is_passed) {
                    if (bindings[j].actual_expr != nullptr) {
                        val_expr = bindings[j].actual_expr;
                    } else {
                        // Empty slot
                        if (in_p.default_value) {
                            val_expr = in_p.default_value.get();
                        } else {
                            throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + in_p.name + "' without default value in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.3");
                        }
                    }
                } else {
                    // Omitted in call
                    if (in_p.default_value) {
                        val_expr = in_p.default_value.get();
                    } else {
                        throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + in_p.name + "' without default value in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.3");
                    }
                }

                caller_nodes[j] = val_expr;
                if (val_expr) {
                    evaluated_args[j] = eval(val_expr, scope);
                } else {
                    evaluated_args[j] = LogicVal::make_x(32);
                }
            }

            LogicVal ret(32, 0, 0);
            if (!target_fn_name.empty()) {
                if (eval_function(target_fn_name, evaluated_args, ret, caller_nodes)) {
                    return ret;
                }
            }
            if (eval_function(scoped_fn, evaluated_args, ret, caller_nodes)) {
                return ret;
            }
            if (eval_function(fn_call->func_name, evaluated_args, ret, caller_nodes)) {
                return ret;
            }
            return LogicVal::make_x(32);
        }

        std::vector<LogicVal> evaluated_args;
        std::vector<ExpressionNode*> caller_nodes;
        for (const auto& a : fn_call->args) {
            evaluated_args.push_back(a ? eval(a.get(), scope) : LogicVal::make_x(32));
            caller_nodes.push_back(a.get());
        }

        LogicVal ret(32, 0, 0);

        if (eval_function(scoped_fn, evaluated_args, ret, caller_nodes)) {
            return ret;
        }
        if (eval_function(fn_call->func_name, evaluated_args, ret, caller_nodes)) {
            return ret;
        }
        if (current_bp) {
            for (const auto& kv : current_bp->active_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    if (eval_function(kv.second.first + "::" + kv.second.second, evaluated_args, ret, caller_nodes)) {
                        return ret;
                    }
                }
            }
            for (const auto& pkg : current_bp->active_wildcard_imports) {
                if (eval_function(pkg + "::" + fn_call->func_name, evaluated_args, ret, caller_nodes)) {
                    return ret;
                }
            }
        }
        return LogicVal::make_x(32);
    }

    if (auto ident = dynamic_cast<IdentifierNode*>(expr)) return eval_identifier(ident, scope);

    if (auto rep = dynamic_cast<ReplicateNode*>(expr)) return eval_replicate(rep, scope);

    if (auto ucat = dynamic_cast<UnpackedConcatNode*>(expr)) {
        if (const PackedStructType* st = infer_struct_for_pattern(ucat, scope)) {
            return eval_struct_pattern(ucat, *st, scope);
        }
        auto arr_elems = eval_array_expr(ucat, scope);
        uint32_t total_w = 0;
        for (const auto& e : arr_elems) total_w += e.width;
        if (total_w == 0) total_w = 32;
        LogicVal res(total_w, 0, 0);
        uint32_t cur_offset = total_w;
        for (const auto& e : arr_elems) {
            if (cur_offset >= e.width) cur_offset -= e.width;
            else cur_offset = 0;
            res.deposit_slice(cur_offset, e.width, e);
        }
        res.is_unpacked = true;
        res.unpacked_elements = std::move(arr_elems);
        return res;
    }

    if (auto pm = dynamic_cast<PatternMemberNode*>(expr)) {
        return eval(pm->value.get(), scope);
    }

    if (auto cat = dynamic_cast<ConcatNode*>(expr)) return eval_concat(cat, scope);

    if (auto sc = dynamic_cast<StreamingConcatNode*>(expr)) {
        return eval_streaming_concat(sc, scope);
    }

    if (auto idx_node = dynamic_cast<IndexSelectNode*>(expr)) return eval_index_select(idx_node, scope);

    if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
        LogicVal val = eval(un->operand.get(), scope);

        if (val.is_real) {
            if (un->op == "+") return val;
            if (un->op == "-") return LogicVal::make_real(-val.real_val);
            if (un->op == "!") return LogicVal::make_known(1, (val.real_val == 0.0) ? 1 : 0);
        }

        // 2-State fast path (<= 64-bit, known)
        if (val.is_clean_2state_64()) {
            uint64_t a = val.get_raw_u64();
            uint64_t mask = (val.width >= 64) ? ~0ULL : ((1ULL << val.width) - 1);
            if (un->op == "!") {
                return LogicVal::from_u64_2state((a == 0) ? 1 : 0, 1);
            }
            if (un->op == "~") {
                return LogicVal::from_u64_2state((~a) & mask, val.width);
            }
            if (un->op == "+") {
                return val;
            }
            if (un->op == "-") {
                uint64_t neg_a = (~a + 1) & mask;
                return LogicVal::from_u64_2state(neg_a, val.width, true);
            }
            if (un->op == "&") {
                return LogicVal::from_u64_2state(((a & mask) == mask) ? 1 : 0, 1);
            }
            if (un->op == "~&") {
                return LogicVal::from_u64_2state(((a & mask) == mask) ? 0 : 1, 1);
            }
            if (un->op == "|") {
                return LogicVal::from_u64_2state((a != 0) ? 1 : 0, 1);
            }
            if (un->op == "~|") {
                return LogicVal::from_u64_2state((a == 0) ? 1 : 0, 1);
            }
            if (un->op == "^") {
                return LogicVal::from_u64_2state(__builtin_parityll(a & mask), 1);
            }
            if (un->op == "~^" || un->op == "^~") {
                return LogicVal::from_u64_2state(!__builtin_parityll(a & mask), 1);
            }
        }

        // Logical and Bitwise Unary
        if (un->op == "!") {
            if (val.is_unknown()) return LogicVal::make_x(1);
            return LogicVal::make_known(1, (val.aval == 0) ? 1 : 0);
        }
        if (un->op == "~") return LogicOps::bitwise_not(val);
        if (un->op == "+") return val;
        if (un->op == "-") {
            if (val.is_unknown()) return LogicVal::make_x(val.width);
            if (val.width <= 64) {
                uint64_t mask = (val.width >= 64) ? ~0ULL : ((1ULL << val.width) - 1);
                uint64_t neg_a = (~val.aval + 1) & mask;
                return LogicVal(val.width, neg_a, 0, true);
            }
            LogicVal res(val.width, 0, 0, true);
            size_t nwords = ((size_t)val.width + 63) / 64;
            res.wide_aval.assign(nwords, 0ULL);
            res.wide_bval.assign(nwords, 0ULL);
            uint64_t carry = 1;
            for (size_t i = 0; i < nwords; ++i) {
                uint64_t cur = (i < val.wide_aval.size()) ? val.wide_aval[i] : ((i == 0) ? val.aval : 0ULL);
                uint64_t inv = ~cur;
                uint64_t sum = inv + carry;
                carry = (sum < inv || (carry && inv == ~0ULL)) ? 1 : 0;
                res.wide_aval[i] = sum;
            }
            res.aval = res.wide_aval.empty() ? 0 : res.wide_aval[0];
            res.mask();
            return res;
        }

        // Unary Reductions (§11.4.3)
        if (un->op == "&")  return LogicOps::reduce_and(val);
        if (un->op == "~&") return LogicOps::reduce_nand(val);
        if (un->op == "|")  return LogicOps::reduce_or(val);
        if (un->op == "~|") return LogicOps::reduce_nor(val);
        if (un->op == "^")  return LogicOps::reduce_xor(val);
        if (un->op == "~^" || un->op == "^~") return LogicOps::reduce_xnor(val);
    }

    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) return eval_binary_op_node(bin, scope);

    if (auto tern = dynamic_cast<TernaryOpNode*>(expr)) {
        LogicVal cond = eval(tern->condition.get(), scope);
        if (cond.is_clean_2state_64()) {
            return (cond.get_raw_u64() != 0) ? eval(tern->true_expr.get(), scope) : eval(tern->false_expr.get(), scope);
        }
        LogicVal t_val = eval(tern->true_expr.get(), scope);
        LogicVal f_val = eval(tern->false_expr.get(), scope);
        return LogicOps::ternary(cond, t_val, f_val);
    }

    return LogicVal::make_x(1);
}

