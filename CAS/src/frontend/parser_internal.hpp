#pragma once
#include "../../include/frontend/parser.hpp"
#include <cctype>
#include <string>

inline bool validate_time_literal_str(const std::string& s) {
    if (s.empty()) return false;
    std::string num_part = "";
    size_t i = 0;
    while (i < s.size() && (std::isdigit(s[i]) || s[i] == '_')) {
        if (s[i] == '_') return false;
        num_part += s[i];
        i++;
    }
    std::string unit_part = s.substr(i);
    if (num_part != "1" && num_part != "10" && num_part != "100") return false;
    if (unit_part != "s" && unit_part != "ms" && unit_part != "us" && unit_part != "ns" && unit_part != "ps" && unit_part != "fs") return false;
    return true;
}

inline bool expr_has_xz(const ExpressionNode* node) {
    if (!node) return false;
    if (auto num = dynamic_cast<const NumberNode*>(node)) {
        return num->bval != 0;
    }
    if (auto rep = dynamic_cast<const ReplicateNode*>(node)) {
        return expr_has_xz(rep->count_expr.get()) || expr_has_xz(rep->target_expr.get());
    }
    if (auto cat = dynamic_cast<const ConcatNode*>(node)) {
        for (const auto& elem : cat->elements) {
            if (expr_has_xz(elem.get())) return true;
        }
        return false;
    }
    if (auto un = dynamic_cast<const UnaryOpNode*>(node)) {
        return expr_has_xz(un->operand.get());
    }
    if (auto bin = dynamic_cast<const BinaryOpNode*>(node)) {
        return expr_has_xz(bin->lhs.get()) || expr_has_xz(bin->rhs.get());
    }
    if (auto tern = dynamic_cast<const TernaryOpNode*>(node)) {
        return expr_has_xz(tern->condition.get()) || expr_has_xz(tern->true_expr.get()) || expr_has_xz(tern->false_expr.get());
    }
    if (auto cast_node = dynamic_cast<const CastNode*>(node)) {
        return expr_has_xz(cast_node->expr.get());
    }
    return false;
}

