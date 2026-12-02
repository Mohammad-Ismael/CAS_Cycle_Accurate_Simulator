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

