#pragma once
#include "../../include/kernel/evaluator.hpp"
#include "../../include/engine.hpp"
#include "../../include/kernel/logic_ops.hpp"
#include "../../include/frontend/parser.hpp"
#include "../../include/kernel/trace_buffer.hpp"
#include "../../include/kernel/vpi_runtime.hpp"
#include <iostream>
#include <iomanip>
#include <cstdio>
#include <unordered_set>
#include <cmath>

inline std::string format_real_with_spec(double d, bool pad_zero, int width, int precision, char spec) {
    char buf[128];
    char fmt_spec[32];
    if (width > 0 && precision >= 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d.%d%c", pad_zero ? "0" : "", width, precision, spec);
    } else if (precision >= 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%.%d%c", precision, spec);
    } else if (width > 0) {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d%c", pad_zero ? "0" : "", width, spec);
    } else {
        std::snprintf(fmt_spec, sizeof(fmt_spec), "%%%c", spec);
    }
    std::snprintf(buf, sizeof(buf), fmt_spec, d);
    return std::string(buf);
}
#include <functional>
#include <queue>

inline void print_default_dec(const LogicVal& val) {
    std::string s;
    int def_w = 1;
    if (val.is_signed) {
        s = std::to_string(val.to_signed());
        if (val.width <= 8) def_w = 5;
        else if (val.width <= 16) def_w = 7;
        else if (val.width <= 32) def_w = 14;
        else def_w = 22;
    } else {
        if (val.width <= 64) s = std::to_string(val.aval);
        else s = val.to_dec_string();
        if (val.width == 1) def_w = 1;
        else if (val.width <= 4) def_w = 2;
        else if (val.width <= 32) def_w = 10;
        else def_w = (int)std::ceil(val.width * 0.30103);
    }
    int pad = def_w - (int)s.size();
    if (pad > 0) std::cout << std::string(pad, ' ');
    std::cout << s;
}


#include "evaluator_internal.hpp"

inline uint64_t scale_delay_ticks(uint64_t raw_d, const BoundProcess& bp) {
    if (raw_d == 0) return 0;
    return (bp.cached_delay_scale > 0.0)
        ? (uint64_t)std::llround((double)raw_d * bp.cached_delay_scale)
        : raw_d;
}
inline LogicVal extend_unsized_literal_if_needed(const ExpressionNode* expr, LogicVal val, uint32_t target_width) {
    if (target_width <= val.width) return val;
    if (auto num = dynamic_cast<const NumberNode*>(expr)) {
        if ((num->is_unbased || !num->explicit_size) && num->width > 0) {
            bool msb_b = (num->bval >> (num->width - 1)) & 1;
            if (num->is_unbased || msb_b) {
                bool msb_a = (num->aval >> (num->width - 1)) & 1;
                LogicVal res(target_width, 0, 0, val.is_signed);
                res.deposit_slice(0, val.width, val);
                for (uint32_t i = val.width; i < target_width; ++i) {
                    res.set_bit(i, msb_a, msb_b);
                }
                res.mask();
                return res;
            }
        }
    }
    return val;
}
