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

    bool handled = false;
    LogicVal res = eval_cast_or_op(expr, scope, handled);
    if (handled) return res;
    res = eval_sys_or_query(expr, scope, handled);
    if (handled) return res;
    res = eval_method_or_call(expr, scope, handled);
    if (handled) return res;
    res = eval_member_or_access(expr, scope, handled);
    if (handled) return res;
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


    if (auto str_node = dynamic_cast<StringNode*>(expr)) {
        return LogicVal::make_string(str_node->value);
    }

    if (auto num = dynamic_cast<NumberNode*>(expr)) return eval_number(num, scope);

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

    if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) return eval_binary_op_node(bin, scope);

    return LogicVal::make_x(1);
}


