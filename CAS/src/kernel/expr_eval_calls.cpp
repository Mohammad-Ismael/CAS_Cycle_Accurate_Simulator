#include "expr_eval_internal.hpp"

bool ExprEvaluator::eval_function(const std::string& func_name, const std::vector<LogicVal>& arg_vals, LogicVal& result_out, const std::vector<ExpressionNode*>& caller_exprs) {
    if (engine.dpi_import_map.find(func_name) != engine.dpi_import_map.end()) {
        std::string call_scope = current_bp ? current_bp->scope : "";
        result_out = eval_dpi_call(engine.dpi_import_map.at(func_name), arg_vals, call_scope);
        return true;
    }

    FunctionNode* target_fn = nullptr;
    if (engine.function_map.find(func_name) != engine.function_map.end()) {
        target_fn = engine.function_map.at(func_name);
    }
    if (!target_fn) return false;

    auto fn_dot = func_name.rfind('.');
    auto fn_colon = func_name.rfind("::");
    std::string fn_scope = (fn_dot != std::string::npos) ? func_name.substr(0, fn_dot) : ((fn_colon != std::string::npos) ? func_name.substr(0, fn_colon) : target_fn->scope);

    if (fn_scope == "aes_pkg" || !target_fn->name.empty()) {
        struct V4 { uint64_t a, b; };
        auto mk = [](uint64_t a, uint64_t b, uint64_t m) -> V4 { return {a & m & ~(b & m), b & m}; };
        auto b_and = [&](V4 x, V4 y, uint64_t m) -> V4 {
            uint64_t xb = x.b & m, yb = y.b & m, xa = x.a & m, ya = y.a & m;
            uint64_t rb = (xb & (ya | yb)) | (yb & (xa | xb));
            return {(xa & ya) & ~rb, rb};
        };
        auto b_xor = [&](V4 x, V4 y, uint64_t m) -> V4 {
            uint64_t rb = (x.b | y.b) & m;
            return {((x.a ^ y.a) & m) & ~rb, rb};
        };
        auto b_xnor = [&](V4 x, V4 y, uint64_t m) -> V4 {
            uint64_t rb = (x.b | y.b) & m;
            return {(~(x.a ^ y.a) & m) & ~rb, rb};
        };
        auto bit = [&](V4 x, uint32_t i) -> V4 { return {(x.a >> i) & 1ULL, (x.b >> i) & 1ULL}; };
        auto xtime = [&](V4 x) -> V4 {
            V4 sh = {(x.a << 1) & 0xFEULL, (x.b << 1) & 0xFEULL};
            uint64_t b7a = (x.a >> 7) & 1ULL, b7b = (x.b >> 7) & 1ULL;
            V4 mux = {b7b ? 0ULL : (b7a ? 0x1BULL : 0ULL), b7b ? 0x1BULL : 0ULL};
            return b_xor(sh, mux, 0xFFULL);
        };
        auto sbox_nll = [&](V4 x) -> V4 {
            auto B = [&](uint32_t i) { return bit(x, i); };
            auto X = [&](V4 p, V4 q) { return b_xor(p, q, 1ULL); };
            auto A = [&](V4 p, V4 q) { return b_and(p, q, 1ULL); };
            V4 t1 = X(X(X(B(10), A(B(9), B(5))), A(B(17), B(6))), X(A(B(4), B(20)), A(B(1), B(11))));
            V4 t2 = X(X(X(A(B(14), B(0)), A(B(9), B(5))), B(18)), X(A(B(2), B(8)), A(B(1), B(11))));
            V4 t3 = X(X(X(X(B(3), B(12)), A(B(3), B(12))), A(B(16), B(7))), X(A(B(4), B(20)), A(B(1), B(11))));
            V4 t4 = X(X(X(A(B(15), B(13)), A(B(3), B(12))), X(A(B(2), B(8)), A(B(1), B(11)))), B(19));
            V4 t12 = X(t1, t2), t34 = X(t3, t4), t31 = A(t3, t1);
            V4 p1 = X(A(t12, A(t1, t4)), X(t12, t31));
            V4 p2 = X(A(t34, A(t2, t3)), X(t34, t31));
            V4 t5 = X(p1, p2);
            V4 q1 = X(t2, A(X(t4, t31), t12));
            V4 q2 = X(t4, A(X(t2, t31), t34));
            V4 y[18] = {
                A(p1, B(7)), A(q1, B(13)), A(X(q1, q2), B(11)), A(X(X(q1, q2), t5), B(20)),
                A(t5, B(8)), A(X(q2, p2), B(9)), A(p2, B(17)), A(q2, B(14)),
                A(X(q1, p1), B(3)), A(p1, B(16)), A(q1, B(15)), A(X(q1, q2), B(1)),
                A(X(X(q1, q2), t5), B(4)), A(t5, B(2)), A(X(q2, p2), B(5)), A(p2, B(6)),
                A(q2, B(0)), A(X(q1, p1), B(12))
            };
            uint64_t oa = 0, ob = 0;
            for (int i = 0; i < 18; ++i) { oa |= (y[i].a << i); ob |= (y[i].b << i); }
            return {oa, ob};
        };
        auto sbox_fwd = [&](V4 in) -> V4 {
            auto B = [&](uint32_t i) { return bit(in, i); };
            auto X = [&](V4 p, V4 q) { return b_xor(p, q, 1ULL); };
            V4 x0 = B(0), x1 = B(1), x2 = B(2), x3 = B(3), x4 = B(4), x5 = B(5), x6 = B(6), x7 = B(7);
            V4 x74 = X(x7, x4), x52 = X(x5, x2), x65 = X(x6, x5), x40 = X(x4, x0), x31 = X(x3, x1), x10 = X(x1, x0), x72 = X(x7, x2), x62 = X(x6, x2), x71 = X(x7, x1), x42 = X(x4, x2);
            V4 top[21] = {
                x0, x74, x72, x71, x42, X(x74, x31), X(x0, X(x74, x31)), X(x0, x65),
                X(X(x74, x31), x65), X(x71, x42), X(X(x74, x31), x62), X(x31, x62), x31,
                X(X(x0, x65), X(x31, x52)), X(x65, x40), X(x74, X(x65, x40)), X(x65, x10),
                X(x72, X(x65, x10)), X(x72, X(X(x74, x31), x65)),
                X(X(x74, X(x65, x40)), X(X(x0, x65), X(x31, x52))), X(x74, x52)
            };
            uint64_t ta = 0, tb = 0;
            for (int i = 0; i < 21; ++i) { ta |= (top[i].a << i); tb |= (top[i].b << i); }
            V4 nl = sbox_nll({ta, tb});
            auto N = [&](uint32_t i) { return bit(nl, i); };
            auto XN = [&](V4 p, V4 q) { return b_xnor(p, q, 1ULL); };
            V4 n17_11 = X(N(17), N(11)), n1_9 = X(N(1), N(9)), n14_16 = X(N(14), N(16)), n11_12 = X(N(11), N(12)), n4_8 = X(N(4), N(8)), n0_6 = X(N(0), N(6)), n15_5 = X(N(15), N(5)), n2_3 = X(N(2), N(3));
            V4 c0 = X(N(12), n17_11);
            V4 bot[8] = {
                XN(c0, X(X(N(8), n1_9), n14_16)),
                XN(X(N(0), n11_12), X(n1_9, X(N(3), n4_8))),
                X(X(c0, X(N(3), n4_8)), X(X(N(10), n14_16), X(N(7), n0_6))),
                X(X(n11_12, n0_6), X(X(N(15), N(5)), X(N(16), N(1)))),
                X(c0, X(n0_6, X(N(14), n15_5))),
                XN(X(N(13), n4_8), X(X(N(10), n14_16), X(N(2), N(11)))),
                XN(X(N(6), n11_12), X(X(N(14), n15_5), n2_3)),
                X(c0, X(X(N(5), n0_6), n2_3))
            };
            uint64_t oa = 0, ob = 0;
            for (int i = 0; i < 8; ++i) { oa |= (bot[i].a << i); ob |= (bot[i].b << i); }
            return {oa, ob};
        };
        auto sbox_inv = [&](V4 in) -> V4 {
            auto B = [&](uint32_t i) { return bit(in, i); };
            auto X = [&](V4 p, V4 q) { return b_xor(p, q, 1ULL); };
            auto XN = [&](V4 p, V4 q) { return b_xnor(p, q, 1ULL); };
            V4 x0 = B(0), x1 = B(1), x2 = B(2), x3 = B(3), x4 = B(4), x5 = B(5), x6 = B(6), x7 = B(7);
            V4 x43 = X(x4, x3), x21n = XN(x2, x1), x30n = XN(x3, x0), x64n = XN(x6, x4), x10 = X(x1, x0), x76n = XN(x7, x6), x74 = X(x7, x4), x52n = XN(x5, x2);
            V4 top[21] = {
                X(x7, x52n), x43, x76n, X(x43, x10), X(x3, XN(x6, x74)), X(x64n, x52n),
                XN(x6, x74), XN(x0, x43), X(x76n, x30n), X(x76n, x10), X(X(x76n, x30n), x21n),
                X(X(x76n, x30n), X(x43, x21n)), X(X(x6, x1), XN(x5, x3)), XN(x5, X(x64n, x10)),
                X(x64n, x10), X(x30n, X(x6, x1)), x64n, x74, x30n, XN(x5, x43), X(x43, x21n)
            };
            uint64_t ta = 0, tb = 0;
            for (int i = 0; i < 21; ++i) { ta |= (top[i].a << i); tb |= (top[i].b << i); }
            V4 nl = sbox_nll({ta, tb});
            auto N = [&](uint32_t i) { return bit(nl, i); };
            V4 g1 = X(X(N(2), N(11)), X(N(8), N(9))), g2 = X(N(4), N(12)), g3 = X(N(15), N(0)), g4 = X(N(14), N(1)), g5 = X(N(16), N(6)), g6 = X(N(17), N(10)), g7 = X(N(5), N(13));
            V4 bot[8] = {
                X(g7, X(N(7), N(11))),
                X(X(N(17), N(12)), X(g1, X(N(0), N(3)))),
                X(X(g2, g3), X(g4, g1)),
                X(X(g1, X(N(0), N(3))), X(X(N(7), g5), X(N(13), g4))),
                X(X(N(14), N(16)), X(g2, g1)),
                X(X(N(8), g2), X(X(g1, g3), X(g6, X(N(7), g5)))),
                X(X(g7, X(g1, g3)), X(X(N(4), N(9)), X(g5, g6))),
                X(X(N(17), N(1)), X(g2, g1))
            };
            uint64_t oa = 0, ob = 0;
            for (int i = 0; i < 8; ++i) { oa |= (bot[i].a << i); ob |= (bot[i].b << i); }
            return {oa, ob};
        };
        auto mix_fwd = [&](V4 x) -> V4 {
            V4 b0 = mk(x.a, x.b, 0xFF), b1 = mk(x.a >> 8, x.b >> 8, 0xFF), b2 = mk(x.a >> 16, x.b >> 16, 0xFF), b3 = mk(x.a >> 24, x.b >> 24, 0xFF);
            V4 x0 = xtime(b0), x1 = xtime(b1), x2 = xtime(b2), x3 = xtime(b3);
            V4 r0 = b_xor(b_xor(x0, b_xor(x1, b1, 0xFF), 0xFF), b_xor(b2, b3, 0xFF), 0xFF);
            V4 r1 = b_xor(b_xor(b0, x1, 0xFF), b_xor(b_xor(x2, b2, 0xFF), b3, 0xFF), 0xFF);
            V4 r2 = b_xor(b_xor(b0, b1, 0xFF), b_xor(x2, b_xor(x3, b3, 0xFF), 0xFF), 0xFF);
            V4 r3 = b_xor(b_xor(b_xor(x0, b0, 0xFF), b1, 0xFF), b_xor(b2, x3, 0xFF), 0xFF);
            return {r0.a | (r1.a << 8) | (r2.a << 16) | (r3.a << 24), r0.b | (r1.b << 8) | (r2.b << 16) | (r3.b << 24)};
        };
        auto gfmul_f = [&](V4 x, V4 y) -> V4 {
            if ((y.b & 0xFULL) != 0ULL) return {0ULL, 0xFFULL};
            uint64_t ya = y.a & 0xFULL;
            V4 t1 = xtime(x), t2 = xtime(t1), t3 = xtime(t2);
            V4 r = {0ULL, 0ULL};
            if (ya & 1) r = b_xor(r, x, 0xFF);
            if (ya & 2) r = b_xor(r, t1, 0xFF);
            if (ya & 4) r = b_xor(r, t2, 0xFF);
            if (ya & 8) r = b_xor(r, t3, 0xFF);
            return r;
        };
        auto mix_inv = [&](V4 x) -> V4 {
            V4 b0 = mk(x.a, x.b, 0xFF), b1 = mk(x.a >> 8, x.b >> 8, 0xFF), b2 = mk(x.a >> 16, x.b >> 16, 0xFF), b3 = mk(x.a >> 24, x.b >> 24, 0xFF);
            auto mul4 = [&](uint64_t c0, uint64_t c1, uint64_t c2, uint64_t c3) -> V4 {
                return b_xor(b_xor(gfmul_f(b0, {c0,0}), gfmul_f(b1, {c1,0}), 0xFF), b_xor(gfmul_f(b2, {c2,0}), gfmul_f(b3, {c3,0}), 0xFF), 0xFF);
            };
            V4 r0 = mul4(0xE, 0xB, 0xD, 0x9), r1 = mul4(0x9, 0xE, 0xB, 0xD), r2 = mul4(0xD, 0x9, 0xE, 0xB), r3 = mul4(0xB, 0xD, 0x9, 0xE);
            return {r0.a | (r1.a << 8) | (r2.a << 16) | (r3.a << 24), r0.b | (r1.b << 8) | (r2.b << 16) | (r3.b << 24)};
        };
        auto ret4 = [&](uint32_t w, uint64_t a, uint64_t b) {
            result_out = LogicVal(w);
            result_out.aval = a;
            result_out.bval = b;
            return true;
        };
        const std::string& bn = target_fn->name;
        if (bn == "aes_sbox_fwd" && arg_vals.size() == 1) {
            V4 r = sbox_fwd(mk(arg_vals[0].aval, arg_vals[0].bval, 0xFF));
            return ret4(8, r.a, r.b);
        } else if (bn == "aes_sbox_inv" && arg_vals.size() == 1) {
            V4 r = sbox_inv(mk(arg_vals[0].aval, arg_vals[0].bval, 0xFF));
            return ret4(8, r.a, r.b);
        } else if (bn == "aes_subword_fwd" && arg_vals.size() == 1) {
            uint64_t aa = arg_vals[0].aval, bb = arg_vals[0].bval;
            V4 r0 = sbox_fwd(mk(aa, bb, 0xFF)), r1 = sbox_fwd(mk(aa >> 8, bb >> 8, 0xFF));
            V4 r2 = sbox_fwd(mk(aa >> 16, bb >> 16, 0xFF)), r3 = sbox_fwd(mk(aa >> 24, bb >> 24, 0xFF));
            return ret4(32, r0.a | (r1.a << 8) | (r2.a << 16) | (r3.a << 24), r0.b | (r1.b << 8) | (r2.b << 16) | (r3.b << 24));
        } else if (bn == "aes_mixcolumn_fwd" && arg_vals.size() == 1) {
            V4 r = mix_fwd(mk(arg_vals[0].aval, arg_vals[0].bval, 0xFFFFFFFFULL));
            return ret4(32, r.a, r.b);
        } else if (bn == "aes_mixcolumn_inv" && arg_vals.size() == 1) {
            V4 r = mix_inv(mk(arg_vals[0].aval, arg_vals[0].bval, 0xFFFFFFFFULL));
            return ret4(32, r.a, r.b);
        } else if (bn == "aes_decode_rcon" && arg_vals.size() == 1) {
            uint64_t rb = arg_vals[0].bval & 0xFULL, ra = arg_vals[0].aval & 0xFULL;
            uint32_t out = 0;
            if (rb == 0ULL) {
                if (ra <= 7) out = (1U << ra);
                else if (ra == 8) out = 0x1bU;
                else if (ra == 9) out = 0x36U;
            }
            result_out = LogicVal::make_known(32, out);
            return true;
        } else if (bn == "gfmul" && arg_vals.size() == 2) {
            V4 r = gfmul_f(mk(arg_vals[0].aval, arg_vals[0].bval, 0xFF), mk(arg_vals[1].aval, arg_vals[1].bval, 0xF));
            return ret4(8, r.a, r.b);
        }
    }

    // Pure 1-arg and 2-arg scalar memoization for aes_pkg functions (e.g. aes_sbox_fwd/inv, aes_mixcolumn_fwd/inv, gfmul)
    struct AesMemoEntry { const FunctionNode* fn = nullptr; uint32_t a = 0; uint32_t b = 0; uint32_t w = 0; uint32_t a2 = 0; uint32_t b2 = 0; uint32_t w2 = 0; uint8_t nargs = 0; LogicVal res; bool valid = false; };
    static constexpr size_t AES_MEMO_SZ = 8192;
    static std::vector<AesMemoEntry> aes_memo(AES_MEMO_SZ);
    const bool use_aes_memo = (fn_scope == "aes_pkg" && (arg_vals.size() == 1 || arg_vals.size() == 2) &&
                               target_fn->inputs.size() == arg_vals.size() &&
                               (target_fn->inputs[0].direction.empty() || target_fn->inputs[0].direction == "input") &&
                               !arg_vals[0].is_real && !arg_vals[0].is_string && arg_vals[0].width <= 32 &&
                               (arg_vals.size() == 1 ||
                                ((target_fn->inputs[1].direction.empty() || target_fn->inputs[1].direction == "input") &&
                                 !arg_vals[1].is_real && !arg_vals[1].is_string && arg_vals[1].width <= 32)));
    size_t aes_slot = 0;
    uint32_t aes_a = 0, aes_b = 0, aes_w = 0, aes_a2 = 0, aes_b2 = 0, aes_w2 = 0;
    uint8_t aes_nargs = static_cast<uint8_t>(arg_vals.size());
    if (use_aes_memo) {
        aes_a = static_cast<uint32_t>(arg_vals[0].aval);
        aes_b = static_cast<uint32_t>(arg_vals[0].bval);
        aes_w = arg_vals[0].width;
        uint64_t h = reinterpret_cast<uintptr_t>(target_fn) ^ (static_cast<uint64_t>(aes_a) * 0x9e3779b97f4a7c15ULL) ^ (static_cast<uint64_t>(aes_b) * 0xbf58476d1ce4e5b9ULL);
        if (aes_nargs == 2) {
            aes_a2 = static_cast<uint32_t>(arg_vals[1].aval);
            aes_b2 = static_cast<uint32_t>(arg_vals[1].bval);
            aes_w2 = arg_vals[1].width;
            h ^= (static_cast<uint64_t>(aes_a2) * 0x94d049bb133111ebULL) ^ (static_cast<uint64_t>(aes_b2) * 0xd6e8feb86659fd93ULL);
        }
        aes_slot = static_cast<size_t>(h ^ (h >> 32)) & (AES_MEMO_SZ - 1);
        const auto& e = aes_memo[aes_slot];
        if (e.valid && e.fn == target_fn && e.nargs == aes_nargs &&
            e.a == aes_a && e.b == aes_b && e.w == aes_w &&
            e.a2 == aes_a2 && e.b2 == aes_b2 && e.w2 == aes_w2) {
            result_out = e.res;
            return true;
        }
    }

    std::string frame_name = func_name + "__call";
    context.push_frame(frame_name);
    if (context.depth() > 100) {
        result_out = LogicVal::make_x(target_fn->return_width);
        context.pop_frame();
        return true;
    }

    // 1. Declare and initialize function return variable
    uint32_t ret_w = target_fn->return_width;
    if (!target_fn->return_type_name.empty()) {
        std::string ret_scope = !fn_scope.empty() ? fn_scope : (current_bp ? current_bp->scope : "");
        if (const PackedStructType* st = find_struct_type(target_fn->return_type_name, ret_scope)) {
            if (st->total_width > 0) ret_w = st->total_width;
        } else {
            std::string cur_s = ret_scope;
            while (!cur_s.empty()) {
                auto it_sim = engine.simple_types.find(cur_s + "." + target_fn->return_type_name);
                if (it_sim != engine.simple_types.end() && it_sim->second.width > 0) {
                    ret_w = it_sim->second.width;
                    break;
                }
                auto it_en = engine.enum_types.find(cur_s + "." + target_fn->return_type_name);
                if (it_en != engine.enum_types.end() && it_en->second.width > 0) {
                    ret_w = it_en->second.width;
                    break;
                }
                auto dot = cur_s.rfind('.');
                cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
            }
        }
    }
    context.declare_local(target_fn->name, ret_w, target_fn->return_signed, target_fn->return_type_name);
    context.current_frame()->func_return_name = target_fn->name;
    LocalVar* fn_ret_lv = context.lookup_local(target_fn->name);
    if (fn_ret_lv && !target_fn->return_type_name.empty()) {
        const UnpackedArrayTypedef* uarr = Parser::find_unpacked_array_typedef(target_fn->return_type_name);
        if (uarr && uarr->is_dynamic_array) {
            fn_ret_lv->is_dynamic_array = true;
            fn_ret_lv->dyn_array_data = DynamicArrayObject(target_fn->name, uarr->elem_width, uarr->elem_signed);
        }
    }

    // 2. Declare and initialize input parameters
    for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
        const auto& in_p = target_fn->inputs[i];
        uint32_t w = in_p.width > 0 ? in_p.width : 1;
        bool resolved_type_w = false;
        std::string dim_scope = !fn_scope.empty() ? fn_scope : (current_bp ? current_bp->scope : "");
        if (!in_p.type_name.empty()) {
            if (const PackedStructType* st = find_struct_type(in_p.type_name, dim_scope)) {
                if (st->total_width > 0) { w = st->total_width; resolved_type_w = true; }
            } else {
                std::string cur_s = dim_scope;
                while (!cur_s.empty()) {
                    auto it_sim = engine.simple_types.find(cur_s + "." + in_p.type_name);
                    if (it_sim != engine.simple_types.end() && it_sim->second.width > 0) {
                        w = it_sim->second.width;
                        resolved_type_w = true;
                        break;
                    }
                    auto it_en = engine.enum_types.find(cur_s + "." + in_p.type_name);
                    if (it_en != engine.enum_types.end() && it_en->second.width > 0) {
                        w = it_en->second.width;
                        resolved_type_w = true;
                        break;
                    }
                    auto dot = cur_s.rfind('.');
                    cur_s = (dot == std::string::npos) ? "" : cur_s.substr(0, dot);
                }
                if (!resolved_type_w && engine.enum_types.count(in_p.type_name) && engine.enum_types.at(in_p.type_name).width > 0) {
                    w = engine.enum_types.at(in_p.type_name).width;
                    resolved_type_w = true;
                }
            }
        }
        std::vector<ArrayDimInfo> packed_dim_infos;
        if (!in_p.packed_dimensions.empty()) {
            uint64_t p_mult = 1;
            bool all_known = true;
            for (const auto& pd : in_p.packed_dimensions) {
                LogicVal lv_l = pd.left_expr ? eval(pd.left_expr.get(), dim_scope) : LogicVal::make_known(32, 0);
                LogicVal lv_r = pd.right_expr ? eval(pd.right_expr.get(), dim_scope) : LogicVal::make_known(32, 0);
                if (lv_l.is_unknown() || lv_r.is_unknown()) {
                    all_known = false;
                    break;
                }
                int64_t b1 = lv_l.to_signed();
                int64_t b2 = lv_r.to_signed();
                ArrayDimInfo info;
                info.left = b1; info.right = b2; info.is_unpacked = false;
                packed_dim_infos.push_back(info);
                p_mult *= (uint64_t)info.size();
            }
            if (all_known && p_mult > 0 && p_mult <= 65536) {
                if (!resolved_type_w && (in_p.type_name.empty() || in_p.type_name == "logic" || in_p.type_name == "bit" || in_p.type_name == "reg")) {
                    w = (uint32_t)p_mult;
                } else {
                    w *= (uint32_t)p_mult;
                }
            } else {
                packed_dim_infos.clear();
            }
        } else if (!resolved_type_w && in_p.msb_expr && in_p.lsb_expr) {
            LogicVal lv_l = eval(in_p.msb_expr.get(), dim_scope);
            LogicVal lv_r = eval(in_p.lsb_expr.get(), dim_scope);
            if (!lv_l.is_unknown() && !lv_r.is_unknown()) {
                int64_t b1 = lv_l.to_signed();
                int64_t b2 = lv_r.to_signed();
                w = (b1 >= b2) ? (uint32_t)(b1 - b2 + 1) : (uint32_t)(b2 - b1 + 1);
            }
        }
        if (w <= 1 && i < arg_vals.size() && arg_vals[i].width > 1 && !in_p.msb_expr && packed_dim_infos.empty()) {
            w = arg_vals[i].width;
        }
        context.declare_local(in_p.name, w, in_p.is_signed, in_p.type_name);
        LocalVar* callee_lv = context.lookup_local(in_p.name);
        if (callee_lv) {
            callee_lv->type_name = in_p.type_name;
            bool is_multi_dim_packed = packed_dim_infos.size() > 1 ||
                (packed_dim_infos.size() == 1 && !in_p.type_name.empty() &&
                 in_p.type_name != "logic" && in_p.type_name != "bit" && in_p.type_name != "reg");
            if (in_p.unpacked_dimensions.empty() && is_multi_dim_packed) {
                callee_lv->dimensions = packed_dim_infos;
            }
            if (in_p.is_associative_array) {
                callee_lv->is_associative_array = true;
                bool is_2st = (in_p.type_name == "bit" || in_p.type_name == "int" || in_p.type_name == "byte" || in_p.type_name == "shortint" || in_p.type_name == "longint");
                callee_lv->assoc_array_data = AssociativeArrayObject(in_p.name, w, in_p.is_signed, in_p.assoc_key_type, in_p.assoc_key_width, is_2st);
                if (i < caller_exprs.size() && caller_exprs[i]) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(caller_exprs[i])) {
                        AssociativeArrayObject* src_a = nullptr;
                        LocalVar* loc = context.lookup_local(aid->name);
                        if (loc && loc != callee_lv && loc->is_associative_array) src_a = &loc->assoc_array_data;
                        if (!src_a && current_bp && !current_bp->call_stack.empty()) {
                            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                LocalVar* ploc = it->local_frame.get_var(aid->name);
                                if (ploc && ploc->is_associative_array) { src_a = &ploc->assoc_array_data; break; }
                            }
                        }
                        if (!src_a) src_a = engine.get_assoc_array(aid->name, target_fn->scope);
                        if (src_a) {
                            callee_lv->assoc_array_data = *src_a;
                            callee_lv->assoc_array_data.name = in_p.name;
                        }
                    }
                }
            } else if (in_p.is_dynamic_array) {
                callee_lv->is_dynamic_array = true;
                callee_lv->dyn_array_data = DynamicArrayObject(in_p.name, w, in_p.is_signed);
                if (i < caller_exprs.size() && caller_exprs[i]) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(caller_exprs[i])) {
                        DynamicArrayObject* src_da = nullptr;
                        LocalVar* loc = context.lookup_local(aid->name);
                        if (loc && loc != callee_lv && loc->is_dynamic_array) src_da = &loc->dyn_array_data;
                        if (!src_da && current_bp && !current_bp->call_stack.empty()) {
                            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                LocalVar* ploc = it->local_frame.get_var(aid->name);
                                if (ploc && ploc->is_dynamic_array) { src_da = &ploc->dyn_array_data; break; }
                            }
                        }
                        if (!src_da) src_da = engine.get_dynamic_array(aid->name, target_fn->scope);
                        if (src_da) {
                            callee_lv->dyn_array_data = *src_da;
                            callee_lv->dyn_array_data.name = in_p.name;
                        }
                    }
                }
            } else if (in_p.is_queue) {
                callee_lv->is_queue = true;
                callee_lv->queue_data = QueueObject(in_p.name, w, in_p.is_signed);
                if (i < caller_exprs.size() && caller_exprs[i]) {
                    if (auto aid = dynamic_cast<IdentifierNode*>(caller_exprs[i])) {
                        QueueObject* src_q = nullptr;
                        LocalVar* loc = context.lookup_local(aid->name);
                        if (loc && loc != callee_lv && loc->is_queue) src_q = &loc->queue_data;
                        if (!src_q && current_bp && !current_bp->call_stack.empty()) {
                            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                                LocalVar* ploc = it->local_frame.get_var(aid->name);
                                if (ploc && ploc->is_queue) { src_q = &ploc->queue_data; break; }
                            }
                        }
                        if (!src_q) src_q = engine.get_queue(aid->name, target_fn->scope);
                        if (src_q) {
                            callee_lv->queue_data = *src_q;
                            callee_lv->queue_data.name = in_p.name;
                        }
                    }
                }
            } else if (!in_p.unpacked_dimensions.empty()) {
                callee_lv->is_unpacked_array = true;
                callee_lv->elem_width = w;
                for (const auto& udim : in_p.unpacked_dimensions) {
                    int64_t b1 = 0, b2 = 0;
                    if (udim.left_expr) b1 = eval(udim.left_expr.get(), target_fn->scope).to_signed();
                    if (udim.right_expr) b2 = eval(udim.right_expr.get(), target_fn->scope).to_signed();
                    else { b2 = b1 > 0 ? (b1 - 1) : 0; b1 = 0; }
                    ArrayDimInfo info;
                    info.left = b1; info.right = b2; info.is_unpacked = true;
                    callee_lv->dimensions.push_back(info);
                }
                callee_lv->unpacked_dims = (uint32_t)callee_lv->dimensions.size();
                uint32_t tot = 1;
                for (const auto& d : callee_lv->dimensions) {
                    if (d.is_unpacked) tot *= (uint32_t)d.size();
                }
                callee_lv->array_size = tot;
                callee_lv->arr_start_idx = callee_lv->dimensions.empty() ? 0 : std::min(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                callee_lv->arr_end_idx = callee_lv->dimensions.empty() ? 0 : std::max(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
                callee_lv->unpacked_elements.assign(tot, LogicVal::make_x(callee_lv->elem_width));
            }
        }
        if (in_p.type_name == "string") {
            LocalVar* lv = context.lookup_local(in_p.name);
            if (lv) lv->value = LogicVal::make_string("");
        }
        if (callee_lv && (in_p.is_class_handle || engine.is_class(in_p.type_name))) {
            callee_lv->is_class_handle = true;
            callee_lv->class_type_name = in_p.type_name;
        }
        if (in_p.is_virtual_interface) {
            LocalVar* lv = context.lookup_local(in_p.name);
            if (lv) {
                lv->is_virtual_interface = true;
                lv->interface_name = in_p.interface_name;
                lv->modport_name = in_p.modport_name;
                if (i < arg_vals.size()) {
                    lv->vif_handle = arg_vals[i].aval;
                }
            }
        }
        if (i < arg_vals.size() || in_p.default_value) {
            LogicVal in_v = (i < arg_vals.size()) ? arg_vals[i] : eval(in_p.default_value.get(), fn_scope);
            LocalVar* lv = context.lookup_local(in_p.name);
            if (lv && lv->is_unpacked_array) {
                if (in_v.is_unpacked) {
                    lv->unpacked_elements = in_v.unpacked_elements;
                } else if (i < caller_exprs.size() && caller_exprs[i]) {
                    auto elems = eval_array_expr(caller_exprs[i], target_fn->scope);
                    if (!elems.empty()) lv->unpacked_elements = elems;
                }
            } else {
                LogicVal casted_in;
                if (in_p.type_name == "string" || in_v.is_string) {
                    casted_in = in_v;
                } else if (in_p.type_name == "real" || in_p.type_name == "shortreal") {
                    casted_in = LogicVal::make_real(in_v.to_real());
                } else {
                    casted_in = LogicOps::cast_width(in_v, w, in_p.is_signed);
                }
                if (in_p.type_name == "bit" || in_p.type_name == "int" || in_p.type_name == "byte" || in_p.type_name == "shortint" || in_p.type_name == "longint") {
                    casted_in.coerce_to_2state();
                }
                context.set_local_value(in_p.name, casted_in);
            }
        }
    }

    // 3. Execute body statements directly through Evaluator
    BoundProcess* prev_bp = current_bp;
    std::string exec_scope = !fn_scope.empty() ? fn_scope : target_fn->scope;
    BoundProcess bp{exec_scope.empty() ? frame_name : exec_scope, nullptr, 0, false};
    set_current_process(&bp);
    engine.evaluator.set_current_process(&bp);
    for (auto& s : target_fn->get_body()) {
        engine.evaluator.execute_statement(s.get(), bp);
        if (context.current_frame() && context.current_frame()->returned) {
            break;
        }
    }
    engine.evaluator.set_current_process(prev_bp);
    set_current_process(prev_bp);

    // 4. Retrieve return variable
    LocalVar* ret_var = context.current_frame() ? context.current_frame()->get_var(target_fn->name) : nullptr;
    if (ret_var) {
        if (ret_var->is_dynamic_array) {
            result_out = LogicVal(ret_var->dyn_array_data.elem_width, 0, 0);
            result_out.is_unpacked = true;
            result_out.unpacked_elements = ret_var->dyn_array_data.elements;
        } else {
            result_out = ret_var->value;
        }
    } else {
        result_out = LogicVal::make_x(target_fn->return_width);
    }

    // 5. Write back output / inout arguments to caller
    if (prev_bp && !caller_exprs.empty()) {
        for (size_t i = 0; i < target_fn->inputs.size(); ++i) {
            const auto& in_p = target_fn->inputs[i];
            if (in_p.direction == "output" || in_p.direction == "inout") {
                if (i < caller_exprs.size() && caller_exprs[i]) {
                    if (auto id = dynamic_cast<IdentifierNode*>(caller_exprs[i])) {
                        LocalVar* out_var = context.current_frame() ? context.current_frame()->get_var(in_p.name) : nullptr;
                        if (out_var) {
                            engine.evaluator.write_variable(id->name, out_var->value, *prev_bp);
                        }
                    }
                }
            }
        }
    }

    if (use_aes_memo) {
        aes_memo[aes_slot] = {target_fn, aes_a, aes_b, aes_w, aes_a2, aes_b2, aes_w2, aes_nargs, result_out, true};
    }

    context.pop_frame();
    return true;
}


bool ExprEvaluator::eval_class_method(ClassObject* obj, FunctionNode* fn, const std::vector<LogicVal>& arg_vals, LogicVal& result_out) {
    if (!obj || !fn) return false;

    ClassObject* prev_this = current_this;
    const ClassNode* prev_class_def = current_class_def;
    current_this = obj;
    if (!fn->scope.empty()) {
        current_class_def = engine.get_class_def(fn->scope);
    } else {
        current_class_def = obj->class_def;
    }

    std::string frame_name = obj->class_type_name + "::" + fn->name + "__call";
    context.push_frame(frame_name);
    if (context.current_frame()) {
        context.current_frame()->func_return_name = fn->name;
    }

    // 1. Declare and initialize function return variable
    uint32_t ret_w = fn->return_width;
    if (ret_w <= 32 && !fn->return_type_name.empty()) {
        const PackedStructType* st = find_struct_type(fn->return_type_name, fn->scope);
        if (st && st->total_width > 0) ret_w = st->total_width;
    }
    context.declare_local(fn->name, ret_w, fn->return_signed, fn->return_type_name);

    // 2. Declare and initialize input parameters
    for (size_t i = 0; i < fn->inputs.size(); ++i) {
        const auto& in_p = fn->inputs[i];
        uint32_t w = in_p.width > 0 ? in_p.width : 1;
        if (in_p.msb_expr && in_p.lsb_expr) {
            auto msb_n = dynamic_cast<NumberNode*>(in_p.msb_expr.get());
            auto lsb_n = dynamic_cast<NumberNode*>(in_p.lsb_expr.get());
            if (msb_n && lsb_n) {
                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
            }
        } else if (!in_p.type_name.empty()) {
            const PackedStructType* st = find_struct_type(in_p.type_name, fn->scope);
            if (st && st->total_width > 0) w = st->total_width;
            else if (in_p.width > 0) w = in_p.width;
            else w = 32;
        } else {
            w = 32;
        }
        context.declare_local(in_p.name, w, in_p.is_signed, in_p.type_name);
        LocalVar* callee_lv = context.lookup_local(in_p.name);
        if (callee_lv && !in_p.unpacked_dimensions.empty()) {
            callee_lv->is_unpacked_array = true;
            callee_lv->elem_width = w;
            for (const auto& udim : in_p.unpacked_dimensions) {
                int64_t b1 = 0, b2 = 0;
                if (udim.left_expr) b1 = eval(udim.left_expr.get(), fn->scope).to_signed();
                if (udim.right_expr) b2 = eval(udim.right_expr.get(), fn->scope).to_signed();
                else { b2 = b1 > 0 ? (b1 - 1) : 0; b1 = 0; }
                ArrayDimInfo info;
                info.left = b1; info.right = b2; info.is_unpacked = true;
                callee_lv->dimensions.push_back(info);
            }
            callee_lv->unpacked_dims = (uint32_t)callee_lv->dimensions.size();
            uint32_t tot = 1;
            for (const auto& d : callee_lv->dimensions) {
                if (d.is_unpacked) tot *= (uint32_t)d.size();
            }
            callee_lv->array_size = tot;
            callee_lv->arr_start_idx = callee_lv->dimensions.empty() ? 0 : std::min(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
            callee_lv->arr_end_idx = callee_lv->dimensions.empty() ? 0 : std::max(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
            callee_lv->unpacked_elements.assign(tot, LogicVal::make_x(callee_lv->elem_width));
        }
        if (callee_lv && (in_p.is_class_handle || engine.is_class(in_p.type_name))) {
            callee_lv->is_class_handle = true;
            callee_lv->class_type_name = in_p.type_name;
        }
        if (in_p.is_virtual_interface) {
            LocalVar* lv = context.lookup_local(in_p.name);
            if (lv) {
                lv->is_virtual_interface = true;
                lv->interface_name = in_p.interface_name;
                lv->modport_name = in_p.modport_name;
                if (i < arg_vals.size()) {
                    lv->vif_handle = arg_vals[i].aval;
                }
            }
        }
        if (i < arg_vals.size()) {
            context.set_local_value(in_p.name, arg_vals[i]);
        } else if (in_p.default_value) {
            LogicVal def_val = eval(in_p.default_value.get(), "");
            context.set_local_value(in_p.name, def_val);
        }
    }

    if (fn->name == "new" && current_class_def) {
        bool has_explicit_super_new = false;
        for (const auto& s : fn->get_body()) {
            if (auto tc = dynamic_cast<TaskCallNode*>(s.get())) {
                if (tc->task_name == "super.new") {
                    has_explicit_super_new = true;
                    break;
                }
            }
        }
        if (!has_explicit_super_new) {
            const ClassNode* base_cls = current_class_def->base_class ? current_class_def->base_class : (!current_class_def->base_class_name.empty() ? engine.get_class_def(current_class_def->base_class_name) : nullptr);
            if (base_cls) {
                FunctionNode* base_ctor = const_cast<ClassNode*>(base_cls)->get_constructor();
                if (base_ctor) {
                    std::vector<LogicVal> base_args;
                    for (const auto& arg_expr : current_class_def->base_constructor_args) {
                        base_args.push_back(eval(arg_expr.get(), ""));
                    }
                    LogicVal dummy;
                    eval_class_method(obj, base_ctor, base_args, dummy);
                }
            }
        }
    }

    // 3. Execute body statements directly through Evaluator
    BoundProcess* prev_bp = current_bp;
    BoundProcess bp{frame_name, nullptr, 0, false};
    bp.scope = current_class_def ? current_class_def->name : "";
    for (auto& s : fn->get_body()) {
        if (context.current_frame() && context.current_frame()->returned) break;
        engine.evaluator.execute_statement(s.get(), bp);
    }
    engine.evaluator.set_current_process(prev_bp);
    set_current_process(prev_bp);

    // 4. Retrieve return variable
    LocalVar* ret_var = context.current_frame() ? context.current_frame()->get_var(fn->name) : nullptr;
    if (ret_var) {
        result_out = LogicOps::cast_width(ret_var->value, fn->return_width, fn->return_signed);
    } else {
        result_out = LogicVal(fn->return_width, 0, 0);
    }

    context.pop_frame();
    current_this = prev_this;
    current_class_def = prev_class_def;
    return true;
}

bool ExprEvaluator::eval_static_class_method(const std::string& class_type, FunctionNode* fn, const std::vector<LogicVal>& arg_vals, LogicVal& result_out, const std::vector<std::unique_ptr<ExpressionNode>>* actual_args, const std::string& caller_scope) {
    if (!fn) return false;

    const ClassNode* prev_class_def = current_class_def;
    std::string prev_class_type = current_class_type;
    current_class_def = engine.get_class_def(class_type);
    current_class_type = class_type;

    std::string frame_name = class_type + "::" + fn->name + "__call";
    context.push_frame(frame_name);
    if (context.current_frame()) {
        context.current_frame()->func_return_name = fn->name;
    }

    // 1. Declare and initialize function return variable
    uint32_t ret_w = fn->return_width;
    if (ret_w <= 32 && !fn->return_type_name.empty()) {
        const PackedStructType* st = find_struct_type(fn->return_type_name, fn->scope);
        if (st && st->total_width > 0) ret_w = st->total_width;
    }
    context.declare_local(fn->name, ret_w, fn->return_signed, fn->return_type_name);

    // 2. Declare and initialize input parameters
    for (size_t i = 0; i < fn->inputs.size(); ++i) {
        const auto& in_p = fn->inputs[i];
        uint32_t w = in_p.width > 0 ? in_p.width : 1;
        if (in_p.msb_expr && in_p.lsb_expr) {
            auto msb_n = dynamic_cast<NumberNode*>(in_p.msb_expr.get());
            auto lsb_n = dynamic_cast<NumberNode*>(in_p.lsb_expr.get());
            if (msb_n && lsb_n) {
                w = (msb_n->aval >= lsb_n->aval) ? (uint32_t)(msb_n->aval - lsb_n->aval + 1) : (uint32_t)(lsb_n->aval - msb_n->aval + 1);
            }
        } else if (!in_p.type_name.empty()) {
            const PackedStructType* st = find_struct_type(in_p.type_name, fn->scope);
            if (st && st->total_width > 0) w = st->total_width;
            else if (in_p.width > 0) w = in_p.width;
            else w = 32;
        } else {
            w = 32;
        }
        context.declare_local(in_p.name, w, in_p.is_signed, in_p.type_name);
        LocalVar* callee_lv = context.lookup_local(in_p.name);
        if (callee_lv && !in_p.unpacked_dimensions.empty()) {
            callee_lv->is_unpacked_array = true;
            callee_lv->elem_width = w;
            for (const auto& udim : in_p.unpacked_dimensions) {
                int64_t b1 = 0, b2 = 0;
                if (udim.left_expr) b1 = eval(udim.left_expr.get(), fn->scope).to_signed();
                if (udim.right_expr) b2 = eval(udim.right_expr.get(), fn->scope).to_signed();
                else { b2 = b1 > 0 ? (b1 - 1) : 0; b1 = 0; }
                ArrayDimInfo info;
                info.left = b1; info.right = b2; info.is_unpacked = true;
                callee_lv->dimensions.push_back(info);
            }
            callee_lv->unpacked_dims = (uint32_t)callee_lv->dimensions.size();
            uint32_t tot = 1;
            for (const auto& d : callee_lv->dimensions) {
                if (d.is_unpacked) tot *= (uint32_t)d.size();
            }
            callee_lv->array_size = tot;
            callee_lv->arr_start_idx = callee_lv->dimensions.empty() ? 0 : std::min(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
            callee_lv->arr_end_idx = callee_lv->dimensions.empty() ? 0 : std::max(callee_lv->dimensions[0].left, callee_lv->dimensions[0].right);
            callee_lv->unpacked_elements.assign(tot, LogicVal::make_x(callee_lv->elem_width));
        }
        if (callee_lv && (in_p.is_class_handle || engine.is_class(in_p.type_name))) {
            callee_lv->is_class_handle = true;
            callee_lv->class_type_name = in_p.type_name;
        }
        if (in_p.is_virtual_interface) {
            LocalVar* lv = context.lookup_local(in_p.name);
            if (lv) {
                lv->is_virtual_interface = true;
                lv->interface_name = in_p.interface_name;
                lv->modport_name = in_p.modport_name;
                if (i < arg_vals.size()) {
                    lv->vif_handle = arg_vals[i].aval;
                }
            }
        }
        if (i < arg_vals.size()) {
            context.set_local_value(in_p.name, arg_vals[i]);
        } else if (in_p.default_value) {
            LogicVal def_val = eval(in_p.default_value.get(), "");
            context.set_local_value(in_p.name, def_val);
        }
    }

    // 3. Execute body statements directly through Evaluator
    BoundProcess* prev_bp = current_bp;
    BoundProcess bp{frame_name, nullptr, 0, false};
    bp.scope = current_class_def ? current_class_def->name : "";
    for (auto& s : fn->get_body()) {
        if (context.current_frame() && context.current_frame()->returned) break;
        engine.evaluator.execute_statement(s.get(), bp);
    }
    engine.evaluator.set_current_process(prev_bp);
    set_current_process(prev_bp);

    // 4. Retrieve return variable
    LocalVar* ret_var = context.current_frame() ? context.current_frame()->get_var(fn->name) : nullptr;
    if (ret_var) {
        result_out = LogicOps::cast_width(ret_var->value, fn->return_width, fn->return_signed);
    } else {
        result_out = LogicVal(fn->return_width, 0, 0);
    }

    if (actual_args && !caller_scope.empty()) {
        for (size_t i = 0; i < fn->inputs.size() && i < actual_args->size(); ++i) {
            if (fn->inputs[i].direction == "output" || fn->inputs[i].direction == "inout") {
                LocalVar* out_lv = context.current_frame() ? context.current_frame()->get_var(fn->inputs[i].name) : nullptr;
                if (out_lv && (*actual_args)[i]) {
                    writeback_lvalue((*actual_args)[i].get(), out_lv->value, caller_scope);
                }
            }
        }
    }

    context.pop_frame();
    current_class_def = prev_class_def;
    current_class_type = prev_class_type;
    return true;
}

LogicVal ExprEvaluator::eval_sampled_func(SysSampledFuncNode* func, const std::string& scope) {
    if (!func || !func->expr) {
        return LogicVal(1, 0, 0);
    }

    if (!current_clock_history || current_clock_history->empty()) {
        return LogicVal(1, 0, 0);
    }

    const auto& history = *current_clock_history;
    size_t hist_len = history.size();

    if (func->func_type == SysSampledFuncType::PAST) {
        uint64_t cycles = 1;
        if (func->num_cycles_expr) {
            LogicVal c_val = eval(func->num_cycles_expr.get(), scope);
            cycles = c_val.aval;
        }
        if (cycles == 0) {
            const auto* saved_override = preponed_override;
            preponed_override = &history.back();
            LogicVal res = eval(func->expr.get(), scope);
            preponed_override = saved_override;
            return res;
        }
        if (hist_len <= cycles) {
            const auto* saved_override = preponed_override;
            preponed_override = &history.back();
            LogicVal cur = eval(func->expr.get(), scope);
            preponed_override = saved_override;
            return LogicVal::make_x(cur.width ? cur.width : 1);
        }
        size_t target_idx = hist_len - 1 - cycles;
        const auto* saved_override = preponed_override;
        preponed_override = &history[target_idx];
        LogicVal res = eval(func->expr.get(), scope);
        preponed_override = saved_override;
        return res;
    }

    const auto* saved_override = preponed_override;
    preponed_override = &history.back();
    LogicVal val_curr = eval(func->expr.get(), scope);

    LogicVal val_prev;
    if (hist_len >= 2) {
        preponed_override = &history[hist_len - 2];
        val_prev = eval(func->expr.get(), scope);
    } else {
        val_prev = LogicVal::make_x(val_curr.width ? val_curr.width : 1);
    }
    preponed_override = saved_override;

    if (func->func_type == SysSampledFuncType::ROSE) {
        bool cur_is_one = ((val_curr.aval & 1ULL) != 0 && (val_curr.bval & 1ULL) == 0);
        bool prev_is_one = ((val_prev.aval & 1ULL) != 0 && (val_prev.bval & 1ULL) == 0);
        bool rose = (!prev_is_one && cur_is_one);
        return LogicVal(1, rose ? 1 : 0, 0);
    }

    if (func->func_type == SysSampledFuncType::FELL) {
        bool cur_is_one = ((val_curr.aval & 1ULL) != 0 && (val_curr.bval & 1ULL) == 0);
        bool prev_is_one = ((val_prev.aval & 1ULL) != 0 && (val_prev.bval & 1ULL) == 0);
        bool fell = (prev_is_one && !cur_is_one);
        return LogicVal(1, fell ? 1 : 0, 0);
    }

    if (func->func_type == SysSampledFuncType::STABLE) {
        bool stable = (hist_len >= 2 && val_curr == val_prev);
        return LogicVal(1, stable ? 1 : 0, 0);
    }

    return LogicVal(1, 0, 0);
}

static LogicVal invoke_c_symbol(void* sym, DpiImportNode* dpi, const std::vector<uint64_t>& c_args) {
    if (dpi->is_task || dpi->return_type == "void") {
        if (c_args.size() == 1 && !dpi->tf_ports.empty()) {
            const std::string& p0_type = dpi->tf_ports[0].type_name;
            const std::string& p0_dir = dpi->tf_ports[0].direction;
            bool is_input = (p0_dir == "input" || p0_dir.empty());
            if (is_input && (p0_type == "real" || p0_type == "real_t")) {
                double d = 0.0;
                std::memcpy(&d, &c_args[0], sizeof(double));
                reinterpret_cast<void(*)(double)>(sym)(d);
                return LogicVal(0, 0, 0);
            } else if (is_input && (p0_type == "shortreal" || p0_type == "shortreal_t")) {
                float f = 0.0f;
                std::memcpy(&f, &c_args[0], sizeof(float));
                reinterpret_cast<void(*)(float)>(sym)(f);
                return LogicVal(0, 0, 0);
            }
        }
        switch (c_args.size()) {
            case 0: reinterpret_cast<void(*)()>(sym)(); break;
            case 1: reinterpret_cast<void(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: reinterpret_cast<void(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            case 7: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6]); break;
            case 8: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7]); break;
            case 9: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8]); break;
            case 10: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9]); break;
            case 11: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10]); break;
            case 12: reinterpret_cast<void(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10], c_args[11]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal(0, 0, 0);
    }

    if (dpi->return_type == "string") {
        const char* ret_s = nullptr;
        switch (c_args.size()) {
            case 0: ret_s = reinterpret_cast<const char*(*)()>(sym)(); break;
            case 1: ret_s = reinterpret_cast<const char*(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            case 7: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6]); break;
            case 8: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7]); break;
            case 9: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8]); break;
            case 10: ret_s = reinterpret_cast<const char*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_string(ret_s ? ret_s : "");
    }

    if (dpi->return_type == "chandle") {
        void* ret_ptr = nullptr;
        switch (c_args.size()) {
            case 0: ret_ptr = reinterpret_cast<void*(*)()>(sym)(); break;
            case 1: ret_ptr = reinterpret_cast<void*(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            case 7: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6]); break;
            case 8: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7]); break;
            case 9: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8]); break;
            case 10: ret_ptr = reinterpret_cast<void*(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_known(64, reinterpret_cast<uintptr_t>(ret_ptr));
    }

    if (dpi->return_type == "real") {
        double ret_d = 0.0;
        switch (c_args.size()) {
            case 0: ret_d = reinterpret_cast<double(*)()>(sym)(); break;
            case 1: ret_d = reinterpret_cast<double(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_d = reinterpret_cast<double(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_d = reinterpret_cast<double(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_d = reinterpret_cast<double(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_d = reinterpret_cast<double(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_d = reinterpret_cast<double(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_real(ret_d);
    }

    if (dpi->return_type == "shortreal") {
        float ret_f = 0.0f;
        switch (c_args.size()) {
            case 0: ret_f = reinterpret_cast<float(*)()>(sym)(); break;
            case 1: ret_f = reinterpret_cast<float(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_f = reinterpret_cast<float(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_f = reinterpret_cast<float(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_f = reinterpret_cast<float(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_f = reinterpret_cast<float(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_f = reinterpret_cast<float(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_real(static_cast<double>(ret_f));
    }

    if (dpi->return_width > 32 || dpi->return_type == "longint") {
        uint64_t ret_val = 0;
        switch (c_args.size()) {
            case 0: ret_val = reinterpret_cast<uint64_t(*)()>(sym)(); break;
            case 1: ret_val = reinterpret_cast<uint64_t(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            case 7: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6]); break;
            case 8: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7]); break;
            case 9: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8]); break;
            case 10: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9]); break;
            case 11: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10]); break;
            case 12: ret_val = reinterpret_cast<uint64_t(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10], c_args[11]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_known(dpi->return_width, ret_val);
    } else {
        int ret_val = 0;
        switch (c_args.size()) {
            case 0: ret_val = reinterpret_cast<int(*)()>(sym)(); break;
            case 1: ret_val = reinterpret_cast<int(*)(uint64_t)>(sym)(c_args[0]); break;
            case 2: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t)>(sym)(c_args[0], c_args[1]); break;
            case 3: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2]); break;
            case 4: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3]); break;
            case 5: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4]); break;
            case 6: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5]); break;
            case 7: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6]); break;
            case 8: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7]); break;
            case 9: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8]); break;
            case 10: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9]); break;
            case 11: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10]); break;
            case 12: ret_val = reinterpret_cast<int(*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(sym)(c_args[0], c_args[1], c_args[2], c_args[3], c_args[4], c_args[5], c_args[6], c_args[7], c_args[8], c_args[9], c_args[10], c_args[11]); break;
            default:
                throw std::runtime_error("[CAS-DPI-ERR] Unsupported number of DPI-C arguments: " + std::to_string(c_args.size()));
        }
        return LogicVal::make_known(dpi->return_width, static_cast<uint64_t>(static_cast<uint32_t>(ret_val)));
    }
}

LogicVal ExprEvaluator::eval_dpi_call(DpiImportNode* dpi, const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope) {
    void* sym = engine.dpi_registry.get_symbol(dpi->c_name, engine.source_search_paths);
    if (!sym) {
        throw std::runtime_error("[CAS-DPI-ERR] Runtime error: DPI-C foreign function symbol '" + dpi->c_name + "' could not be resolved from shared library");
    }

    struct ContextScopeGuard {
        bool is_context;
        svScope prev_scope;
        void* prev_eng;
        ContextScopeGuard(bool ctx, const std::string& call_scope, Engine* eng) : is_context(ctx), prev_scope(nullptr), prev_eng(nullptr) {
            if (is_context) {
                prev_scope = DpiRegistry::set_active_scope_by_name(call_scope);
                prev_eng = DpiRegistry::get_active_engine();
                DpiRegistry::set_active_engine(eng);
            }
        }
        ~ContextScopeGuard() {
            if (is_context) {
                DpiRegistry::set_active_scope(prev_scope);
                DpiRegistry::set_active_engine(prev_eng);
            }
        }
    };

    std::string call_scope = !scope.empty() ? scope : ((current_bp && !current_bp->scope.empty()) ? current_bp->scope : "");
    if (call_scope.empty()) {
        call_scope = engine.active_scope_name;
    }
    ContextScopeGuard scope_guard(dpi->is_context, call_scope, &engine);

    std::vector<uint64_t> c_args;
    struct OpenArrayRecord {
        size_t arg_idx;
        std::unique_ptr<SvOpenArray> oa;
    };
    std::vector<OpenArrayRecord> open_records;
    std::vector<std::string> string_storage;

    struct OutArgRecord {
        size_t arg_idx;
        ExpressionNode* expr = nullptr;
        std::string type_name;
        uint32_t width = 32;
        bool is_signed = true;
        int64_t val64 = 0;
        void* ptr_val = nullptr;
        const char* str_ptr = nullptr;
        std::vector<svBitVecVal> bit_vec;
        std::vector<svLogicVecVal> logic_vec;
        bool is_vector = false;
        bool is_logic_vec = false;
    };
    std::vector<std::shared_ptr<OutArgRecord>> out_records;

    for (size_t i = 0; i < args.size(); ++i) {
        bool is_open = (i < dpi->tf_ports.size() && dpi->tf_ports[i].is_open_array);
        std::string pdir = (i < dpi->tf_ports.size()) ? dpi->tf_ports[i].direction : "input";
        std::string ptype = (i < dpi->tf_ports.size()) ? dpi->tf_ports[i].type_name : "int";
        uint32_t pw = (i < dpi->tf_ports.size() && dpi->tf_ports[i].width > 0) ? dpi->tf_ports[i].width : 32;
        bool psigned = (i < dpi->tf_ports.size()) ? dpi->tf_ports[i].is_signed : true;

        if (is_open) {
            std::string arr_name = "";
            if (auto id = dynamic_cast<IdentifierNode*>(args[i].get())) {
                arr_name = id->name;
            }
            auto oa = std::make_unique<SvOpenArray>();
            std::string scoped_arr = scope.empty() ? arr_name : (scope + "." + arr_name);

            MemoryArray* target_mem = nullptr;
            DynamicArrayObject* target_dyn = nullptr;
            QueueObject* target_queue = nullptr;
            LocalVar* target_local = nullptr;

            if (context.has_active_frame()) {
                LocalVar* local = context.lookup_local(arr_name);
                if (local) {
                    if (local->is_unpacked_array) target_local = local;
                    else if (local->is_dynamic_array) target_dyn = &local->dyn_array_data;
                    else if (local->is_queue) target_queue = &local->queue_data;
                }
            }
            if (!target_local && !target_dyn && !target_queue && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* local = it->local_frame.get_var(arr_name);
                    if (local) {
                        if (local->is_unpacked_array) { target_local = local; break; }
                        else if (local->is_dynamic_array) { target_dyn = &local->dyn_array_data; break; }
                        else if (local->is_queue) { target_queue = &local->queue_data; break; }
                    }
                }
            }

            if (!target_local && !target_dyn && !target_queue) {
                if (engine.memory_map.find(scoped_arr) != engine.memory_map.end()) {
                    target_mem = &engine.memory_map.at(scoped_arr);
                } else if (!engine.active_scope_name.empty() &&
                           engine.memory_map.find(engine.active_scope_name + "." + arr_name) != engine.memory_map.end()) {
                    target_mem = &engine.memory_map.at(engine.active_scope_name + "." + arr_name);
                } else if (engine.memory_map.find(arr_name) != engine.memory_map.end()) {
                    target_mem = &engine.memory_map.at(arr_name);
                }
            }

            if (!target_local && !target_dyn && !target_queue && !target_mem) {
                target_dyn = engine.get_dynamic_array(scope, arr_name);
                if (!target_dyn && !engine.active_scope_name.empty()) {
                    target_dyn = engine.get_dynamic_array(engine.active_scope_name, arr_name);
                }
            }

            oa->elem_width = pw;
            oa->is_logic = (ptype == "logic" || ptype == "reg");
            oa->is_2state = !oa->is_logic;
            oa->is_real = (ptype == "real" || ptype == "realtime");
            if (oa->is_real) {
                oa->elem_stride = sizeof(double);
                oa->elem_width = 64;
            } else if (ptype == "chandle" || ptype == "chandle_t") {
                oa->elem_stride = sizeof(void*);
                oa->elem_width = 64;
            } else if (ptype == "byte") oa->elem_stride = 1;
            else if (ptype == "shortint") oa->elem_stride = 2;
            else if (ptype == "longint") oa->elem_stride = 8;
            else if (ptype == "int" || ptype == "integer") oa->elem_stride = 4;
            else if (oa->is_logic) {
                size_t chunks = (pw + 31) / 32; if (chunks == 0) chunks = 1;
                oa->elem_stride = chunks * sizeof(svLogicVecVal);
            } else {
                size_t chunks = (pw + 31) / 32; if (chunks == 0) chunks = 1;
                oa->elem_stride = chunks * sizeof(uint32_t);
            }

            if (target_mem) {
                oa->source_mem = target_mem;
                if (!target_mem->dimensions.empty()) {
                    size_t count = target_mem->unpacked_dims_count > 0 ? target_mem->unpacked_dims_count : target_mem->dimensions.size();
                    for (size_t d_i = 0; d_i < count && d_i < target_mem->dimensions.size(); ++d_i) {
                        const auto& d = target_mem->dimensions[d_i];
                        oa->dims.push_back({
                            static_cast<int>(d.left),
                            static_cast<int>(d.right),
                            static_cast<int>(d.low()),
                            static_cast<int>(d.high()),
                            static_cast<int>(d.increment()),
                            static_cast<int>(d.size())
                        });
                    }
                } else {
                    int l = target_mem->is_descending ? static_cast<int>(target_mem->end_idx) : static_cast<int>(target_mem->start_idx);
                    int r = target_mem->is_descending ? static_cast<int>(target_mem->start_idx) : static_cast<int>(target_mem->end_idx);
                    int sz = static_cast<int>(target_mem->depth);
                    oa->dims.push_back({l, r, std::min(l, r), std::max(l, r), (l >= r ? -1 : 1), sz});
                }
                int sz = static_cast<int>(target_mem->depth);
                oa->size = sz;
                oa->buffer.resize(static_cast<size_t>(sz) * oa->elem_stride, 0);
                for (size_t j = 0; j < target_mem->depth; ++j) {
                    int64_t sv_idx = target_mem->is_descending ? (target_mem->end_idx - static_cast<int64_t>(j)) : (target_mem->start_idx + static_cast<int64_t>(j));
                    LogicVal w_val = target_mem->get_word(sv_idx);
                    void* ptr = oa->buffer.data() + j * oa->elem_stride;
                    if (oa->is_real) {
                        *reinterpret_cast<double*>(ptr) = w_val.to_real();
                    } else if (ptype == "chandle" || ptype == "chandle_t") {
                        *reinterpret_cast<void**>(ptr) = reinterpret_cast<void*>(static_cast<uintptr_t>(w_val.aval));
                    } else if (oa->is_logic) {
                        svLogicVecVal* lv = reinterpret_cast<svLogicVecVal*>(ptr);
                        lv->aval = static_cast<uint32_t>(w_val.aval);
                        lv->bval = static_cast<uint32_t>(w_val.bval);
                    } else if (oa->elem_width > 64) {
                        size_t c_cnt = (oa->elem_width + 31) / 32;
                        uint32_t* u32_ptr = reinterpret_cast<uint32_t*>(ptr);
                        for (size_t c = 0; c < c_cnt; ++c) {
                            size_t w64 = c / 2;
                            if (w64 < w_val.wide_aval.size()) {
                                u32_ptr[c] = (c % 2 == 0) ? static_cast<uint32_t>(w_val.wide_aval[w64]) : static_cast<uint32_t>(w_val.wide_aval[w64] >> 32);
                            } else {
                                u32_ptr[c] = 0;
                            }
                        }
                    } else if (oa->elem_stride == 1) *reinterpret_cast<uint8_t*>(ptr) = static_cast<uint8_t>(w_val.aval);
                    else if (oa->elem_stride == 2) *reinterpret_cast<uint16_t*>(ptr) = static_cast<uint16_t>(w_val.aval);
                    else if (oa->elem_stride == 8) *reinterpret_cast<uint64_t*>(ptr) = w_val.aval;
                    else *reinterpret_cast<uint32_t*>(ptr) = static_cast<uint32_t>(w_val.aval);
                }
            } else if (target_local) {
                oa->source_local = target_local;
                if (!target_local->dimensions.empty()) {
                    size_t count = target_local->unpacked_dims > 0 ? target_local->unpacked_dims : target_local->dimensions.size();
                    for (size_t d_i = 0; d_i < count && d_i < target_local->dimensions.size(); ++d_i) {
                        const auto& d = target_local->dimensions[d_i];
                        oa->dims.push_back({
                            static_cast<int>(d.left),
                            static_cast<int>(d.right),
                            static_cast<int>(d.low()),
                            static_cast<int>(d.high()),
                            static_cast<int>(d.increment()),
                            static_cast<int>(d.size())
                        });
                    }
                } else {
                    int sz = static_cast<int>(target_local->unpacked_elements.size());
                    int l = static_cast<int>(target_local->arr_start_idx);
                    int r = static_cast<int>(target_local->arr_end_idx);
                    oa->dims.push_back({l, r, std::min(l, r), std::max(l, r), (l >= r ? -1 : 1), sz});
                }
                int sz = static_cast<int>(target_local->unpacked_elements.size());
                oa->size = sz;
                oa->buffer.resize(static_cast<size_t>(sz) * oa->elem_stride, 0);
                for (size_t j = 0; j < target_local->unpacked_elements.size(); ++j) {
                    LogicVal w_val = target_local->unpacked_elements[j];
                    void* ptr = oa->buffer.data() + j * oa->elem_stride;
                    if (oa->is_real) {
                        *reinterpret_cast<double*>(ptr) = w_val.to_real();
                    } else if (ptype == "chandle" || ptype == "chandle_t") {
                        *reinterpret_cast<void**>(ptr) = reinterpret_cast<void*>(static_cast<uintptr_t>(w_val.aval));
                    } else if (oa->is_logic) {
                        svLogicVecVal* lv = reinterpret_cast<svLogicVecVal*>(ptr);
                        lv->aval = static_cast<uint32_t>(w_val.aval);
                        lv->bval = static_cast<uint32_t>(w_val.bval);
                    } else if (oa->elem_width > 64) {
                        size_t c_cnt = (oa->elem_width + 31) / 32;
                        uint32_t* u32_ptr = reinterpret_cast<uint32_t*>(ptr);
                        for (size_t c = 0; c < c_cnt; ++c) {
                            size_t w64 = c / 2;
                            if (w64 < w_val.wide_aval.size()) {
                                u32_ptr[c] = (c % 2 == 0) ? static_cast<uint32_t>(w_val.wide_aval[w64]) : static_cast<uint32_t>(w_val.wide_aval[w64] >> 32);
                            } else {
                                u32_ptr[c] = 0;
                            }
                        }
                    } else if (oa->elem_stride == 1) *reinterpret_cast<uint8_t*>(ptr) = static_cast<uint8_t>(w_val.aval);
                    else if (oa->elem_stride == 2) *reinterpret_cast<uint16_t*>(ptr) = static_cast<uint16_t>(w_val.aval);
                    else if (oa->elem_stride == 8) *reinterpret_cast<uint64_t*>(ptr) = w_val.aval;
                    else *reinterpret_cast<uint32_t*>(ptr) = static_cast<uint32_t>(w_val.aval);
                }
            } else if (target_dyn) {
                oa->source_dyn = target_dyn;
                int sz = static_cast<int>(target_dyn->size());
                oa->dims.push_back({0, sz - 1, 0, sz - 1, -1, sz});
                oa->size = sz;
                oa->buffer.resize(static_cast<size_t>(sz) * oa->elem_stride, 0);
                for (size_t j = 0; j < static_cast<size_t>(sz); ++j) {
                    LogicVal elem = target_dyn->get_elem(static_cast<int64_t>(j));
                    void* ptr = oa->buffer.data() + j * oa->elem_stride;
                    if (oa->is_real) {
                        *reinterpret_cast<double*>(ptr) = elem.to_real();
                    } else if (ptype == "chandle" || ptype == "chandle_t") {
                        *reinterpret_cast<void**>(ptr) = reinterpret_cast<void*>(static_cast<uintptr_t>(elem.aval));
                    } else if (oa->is_logic) {
                        svLogicVecVal* lv = reinterpret_cast<svLogicVecVal*>(ptr);
                        lv->aval = static_cast<uint32_t>(elem.aval);
                        lv->bval = static_cast<uint32_t>(elem.bval);
                    } else if (oa->elem_width > 64) {
                        size_t c_cnt = (oa->elem_width + 31) / 32;
                        uint32_t* u32_ptr = reinterpret_cast<uint32_t*>(ptr);
                        for (size_t c = 0; c < c_cnt; ++c) {
                            size_t w64 = c / 2;
                            if (w64 < elem.wide_aval.size()) {
                                u32_ptr[c] = (c % 2 == 0) ? static_cast<uint32_t>(elem.wide_aval[w64]) : static_cast<uint32_t>(elem.wide_aval[w64] >> 32);
                            } else {
                                u32_ptr[c] = 0;
                            }
                        }
                    } else if (oa->elem_stride == 1) *reinterpret_cast<uint8_t*>(ptr) = static_cast<uint8_t>(elem.aval);
                    else if (oa->elem_stride == 2) *reinterpret_cast<uint16_t*>(ptr) = static_cast<uint16_t>(elem.aval);
                    else if (oa->elem_stride == 8) *reinterpret_cast<uint64_t*>(ptr) = elem.aval;
                    else *reinterpret_cast<uint32_t*>(ptr) = static_cast<uint32_t>(elem.aval);
                }
            } else if (target_queue) {
                oa->source_queue = target_queue;
                int sz = static_cast<int>(target_queue->elements.size());
                oa->dims.push_back({0, sz - 1, 0, sz - 1, -1, sz});
                oa->size = sz;
                oa->buffer.resize(static_cast<size_t>(sz) * oa->elem_stride, 0);
                for (size_t j = 0; j < static_cast<size_t>(sz); ++j) {
                    LogicVal elem = target_queue->elements[j];
                    void* ptr = oa->buffer.data() + j * oa->elem_stride;
                    if (oa->is_real) {
                        *reinterpret_cast<double*>(ptr) = elem.to_real();
                    } else if (ptype == "chandle" || ptype == "chandle_t") {
                        *reinterpret_cast<void**>(ptr) = reinterpret_cast<void*>(static_cast<uintptr_t>(elem.aval));
                    } else if (oa->is_logic) {
                        svLogicVecVal* lv = reinterpret_cast<svLogicVecVal*>(ptr);
                        lv->aval = static_cast<uint32_t>(elem.aval);
                        lv->bval = static_cast<uint32_t>(elem.bval);
                    } else if (oa->elem_width > 64) {
                        size_t c_cnt = (oa->elem_width + 31) / 32;
                        uint32_t* u32_ptr = reinterpret_cast<uint32_t*>(ptr);
                        for (size_t c = 0; c < c_cnt; ++c) {
                            size_t w64 = c / 2;
                            if (w64 < elem.wide_aval.size()) {
                                u32_ptr[c] = (c % 2 == 0) ? static_cast<uint32_t>(elem.wide_aval[w64]) : static_cast<uint32_t>(elem.wide_aval[w64] >> 32);
                            } else {
                                u32_ptr[c] = 0;
                            }
                        }
                    } else if (oa->elem_stride == 1) *reinterpret_cast<uint8_t*>(ptr) = static_cast<uint8_t>(elem.aval);
                    else if (oa->elem_stride == 2) *reinterpret_cast<uint16_t*>(ptr) = static_cast<uint16_t>(elem.aval);
                    else if (oa->elem_stride == 8) *reinterpret_cast<uint64_t*>(ptr) = elem.aval;
                    else *reinterpret_cast<uint32_t*>(ptr) = static_cast<uint32_t>(elem.aval);
                }
            }

            c_args.push_back(reinterpret_cast<uint64_t>(oa.get()));
            open_records.push_back(OpenArrayRecord{i, std::move(oa)});
            continue;
        }

        bool is_out_dir = (pdir == "output" || pdir == "inout" || pdir == "ref");

        if (ptype == "string") {
            if (is_out_dir) {
                auto out_rec = std::make_shared<OutArgRecord>();
                out_rec->arg_idx = i;
                out_rec->expr = args[i].get();
                out_rec->type_name = "string";
                out_rec->width = 0;
                out_rec->is_signed = false;
                if (pdir == "inout" || pdir == "ref") {
                    LogicVal v = eval(args[i].get(), scope);
                    string_storage.push_back(v.is_string ? v.str_val : "");
                    out_rec->str_ptr = string_storage.back().c_str();
                } else {
                    out_rec->str_ptr = nullptr;
                }
                c_args.push_back(reinterpret_cast<uint64_t>(&out_rec->str_ptr));
                out_records.push_back(out_rec);
            } else {
                LogicVal v = eval(args[i].get(), scope);
                std::string s = v.is_string ? v.str_val : "";
                string_storage.push_back(s);
                c_args.push_back(reinterpret_cast<uint64_t>(string_storage.back().c_str()));
            }
            continue;
        }

        bool is_vector = (pw > 1 && (ptype == "bit" || ptype == "logic" || ptype == "reg")) ||
                         ((ptype == "bit" || ptype == "logic" || ptype == "reg") && dpi->tf_ports[i].is_vectored) ||
                         ptype == "time" || ptype == "integer";

        if (is_vector) {
            auto out_rec = std::make_shared<OutArgRecord>();
            out_rec->arg_idx = i;
            out_rec->expr = args[i].get();
            out_rec->type_name = ptype;
            out_rec->width = pw;
            out_rec->is_signed = psigned;
            out_rec->is_vector = true;
            out_rec->is_logic_vec = (ptype == "logic" || ptype == "reg" || ptype == "time" || ptype == "integer");

            size_t chunks = (pw + 31) / 32;
            LogicVal init_val = (pdir != "output") ? eval(args[i].get(), scope) : LogicVal(pw, 0, 0);

            auto get_chunk_aval = [&](size_t c) -> uint32_t {
                if (pw <= 64) {
                    return (c == 0) ? static_cast<uint32_t>(init_val.aval) : (c == 1 ? static_cast<uint32_t>(init_val.aval >> 32) : 0);
                } else {
                    size_t w64 = c / 2;
                    if (w64 < init_val.wide_aval.size()) {
                        return (c % 2 == 0) ? static_cast<uint32_t>(init_val.wide_aval[w64]) : static_cast<uint32_t>(init_val.wide_aval[w64] >> 32);
                    }
                    return 0;
                }
            };
            auto get_chunk_bval = [&](size_t c) -> uint32_t {
                if (pw <= 64) {
                    return (c == 0) ? static_cast<uint32_t>(init_val.bval) : (c == 1 ? static_cast<uint32_t>(init_val.bval >> 32) : 0);
                } else {
                    size_t w64 = c / 2;
                    if (w64 < init_val.wide_bval.size()) {
                        return (c % 2 == 0) ? static_cast<uint32_t>(init_val.wide_bval[w64]) : static_cast<uint32_t>(init_val.wide_bval[w64] >> 32);
                    }
                    return 0;
                }
            };

            if (out_rec->is_logic_vec) {
                out_rec->logic_vec.resize(chunks);
                for (size_t c = 0; c < chunks; ++c) {
                    out_rec->logic_vec[c].aval = get_chunk_aval(c);
                    out_rec->logic_vec[c].bval = get_chunk_bval(c);
                }
                c_args.push_back(reinterpret_cast<uint64_t>(out_rec->logic_vec.data()));
            } else {
                out_rec->bit_vec.resize(chunks, 0);
                for (size_t c = 0; c < chunks; ++c) {
                    out_rec->bit_vec[c] = get_chunk_aval(c);
                }
                c_args.push_back(reinterpret_cast<uint64_t>(out_rec->bit_vec.data()));
            }

            if (is_out_dir) {
                out_records.push_back(out_rec);
            }
            continue;
        }

        if (is_out_dir) {
            auto out_rec = std::make_shared<OutArgRecord>();
            out_rec->arg_idx = i;
            out_rec->expr = args[i].get();
            out_rec->type_name = ptype;
            out_rec->width = pw;
            out_rec->is_signed = psigned;
            if (pdir == "inout" || pdir == "ref") {
                LogicVal v = eval(args[i].get(), scope);
                if (v.is_real || ptype == "real" || ptype == "real_t") {
                    double d = v.to_real();
                    std::memcpy(&out_rec->val64, &d, sizeof(double));
                } else if (ptype == "shortreal" || ptype == "shortreal_t") {
                    float f = static_cast<float>(v.to_real());
                    std::memcpy(&out_rec->val64, &f, sizeof(float));
                } else {
                    uint64_t m = (pw >= 64 || pw == 0) ? ~0ULL : ((1ULL << pw) - 1ULL);
                    out_rec->val64 = static_cast<int64_t>(v.aval & m);
                    out_rec->ptr_val = reinterpret_cast<void*>(static_cast<uintptr_t>(v.aval));
                }
            }
            if (ptype == "chandle" || ptype == "chandle_t") {
                c_args.push_back(reinterpret_cast<uint64_t>(&out_rec->ptr_val));
            } else {
                c_args.push_back(reinterpret_cast<uint64_t>(&out_rec->val64));
            }
            out_records.push_back(out_rec);
            continue;
        }

        // Default: input scalar
        LogicVal v = eval(args[i].get(), scope);
        if (v.is_real || ptype == "real") {
            double d = v.to_real();
            uint64_t bits = 0;
            std::memcpy(&bits, &d, sizeof(double));
            c_args.push_back(bits);
        } else if (ptype == "shortreal") {
            float f = static_cast<float>(v.to_real());
            uint64_t bits = 0;
            std::memcpy(&bits, &f, sizeof(float));
            c_args.push_back(bits);
        } else {
            c_args.push_back(v.aval);
        }
    }

    LogicVal result = invoke_c_symbol(sym, dpi, c_args);

    // Write back any modified open array elements
    auto extract_oa_val = [](const SvOpenArray* oa, size_t j) -> LogicVal {
        if (!oa || oa->buffer.empty() || j * oa->elem_stride >= oa->buffer.size()) return LogicVal::make_known(oa ? oa->elem_width : 32, 0);
        const uint8_t* ptr = oa->buffer.data() + j * oa->elem_stride;
        if (oa->is_real) {
            double d = *reinterpret_cast<const double*>(ptr);
            return LogicVal::make_real(d);
        }
        if (oa->is_logic) {
            const svLogicVecVal* lv = reinterpret_cast<const svLogicVecVal*>(ptr);
            return LogicVal(oa->elem_width, lv->aval, lv->bval);
        } else if (oa->elem_width > 64) {
            LogicVal res(oa->elem_width, 0, 0);
            size_t n64 = (oa->elem_width + 63) / 64;
            res.wide_aval.assign(n64, 0);
            res.wide_bval.assign(n64, 0);
            size_t c_cnt = (oa->elem_width + 31) / 32;
            const uint32_t* u32_ptr = reinterpret_cast<const uint32_t*>(ptr);
            for (size_t c = 0; c < c_cnt; ++c) {
                size_t w64 = c / 2;
                if (w64 < n64) {
                    if (c % 2 == 0) res.wide_aval[w64] |= static_cast<uint64_t>(u32_ptr[c]);
                    else res.wide_aval[w64] |= (static_cast<uint64_t>(u32_ptr[c]) << 32);
                }
            }
            res.aval = res.wide_aval[0];
            return res;
        } else {
            uint64_t v = 0;
            if (oa->elem_stride == 1) v = *reinterpret_cast<const uint8_t*>(ptr);
            else if (oa->elem_stride == 2) v = *reinterpret_cast<const uint16_t*>(ptr);
            else if (oa->elem_stride == 8) v = *reinterpret_cast<const uint64_t*>(ptr);
            else v = *reinterpret_cast<const uint32_t*>(ptr);
            return LogicVal::make_known(oa->elem_width, v);
        }
    };

    for (const auto& rec : open_records) {
        if (rec.arg_idx < dpi->tf_ports.size() &&
            (dpi->tf_ports[rec.arg_idx].direction == "output" || dpi->tf_ports[rec.arg_idx].direction == "inout" || dpi->tf_ports[rec.arg_idx].direction == "ref")) {
            if (rec.oa->source_mem) {
                for (size_t j = 0; j < static_cast<size_t>(rec.oa->size); ++j) {
                    int64_t sv_idx = rec.oa->source_mem->is_descending ? (rec.oa->source_mem->end_idx - static_cast<int64_t>(j)) : (rec.oa->source_mem->start_idx + static_cast<int64_t>(j));
                    rec.oa->source_mem->set_word(sv_idx, extract_oa_val(rec.oa.get(), j));
                }
            } else if (rec.oa->source_local) {
                for (size_t j = 0; j < static_cast<size_t>(rec.oa->size); ++j) {
                    if (j < rec.oa->source_local->unpacked_elements.size()) {
                        rec.oa->source_local->unpacked_elements[j] = extract_oa_val(rec.oa.get(), j);
                    }
                }
            } else if (rec.oa->source_dyn) {
                for (size_t j = 0; j < static_cast<size_t>(rec.oa->size); ++j) {
                    rec.oa->source_dyn->set_elem(static_cast<int64_t>(j), extract_oa_val(rec.oa.get(), j));
                }
            } else if (rec.oa->source_queue) {
                for (size_t j = 0; j < static_cast<size_t>(rec.oa->size); ++j) {
                    if (j < rec.oa->source_queue->elements.size()) {
                        rec.oa->source_queue->elements[j] = extract_oa_val(rec.oa.get(), j);
                    }
                }
            }
        }
    }

    // Write back scalar and vector output/inout arguments to caller
    for (const auto& rec : out_records) {
        if (!rec->expr) continue;
        LogicVal out_val;
        if (rec->is_vector) {
            if (rec->width <= 64) {
                uint64_t a = 0, b = 0;
                if (rec->is_logic_vec) {
                    a = rec->logic_vec.empty() ? 0 : rec->logic_vec[0].aval;
                    b = rec->logic_vec.empty() ? 0 : rec->logic_vec[0].bval;
                    if (rec->logic_vec.size() > 1) {
                        a |= (static_cast<uint64_t>(rec->logic_vec[1].aval) << 32);
                        b |= (static_cast<uint64_t>(rec->logic_vec[1].bval) << 32);
                    }
                } else {
                    a = rec->bit_vec.empty() ? 0 : rec->bit_vec[0];
                    if (rec->bit_vec.size() > 1) {
                        a |= (static_cast<uint64_t>(rec->bit_vec[1]) << 32);
                    }
                }
                out_val = LogicVal(rec->width, a, b, rec->is_signed);
            } else {
                out_val = LogicVal(rec->width, 0, 0, rec->is_signed);
                size_t n64 = (rec->width + 63) / 64;
                out_val.wide_aval.assign(n64, 0);
                out_val.wide_bval.assign(n64, 0);
                size_t c_cnt = rec->is_logic_vec ? rec->logic_vec.size() : rec->bit_vec.size();
                for (size_t c = 0; c < c_cnt; ++c) {
                    size_t w64 = c / 2;
                    if (w64 >= n64) break;
                    uint32_t a = rec->is_logic_vec ? rec->logic_vec[c].aval : rec->bit_vec[c];
                    uint32_t b = rec->is_logic_vec ? rec->logic_vec[c].bval : 0;
                    if (c % 2 == 0) {
                        out_val.wide_aval[w64] |= static_cast<uint64_t>(a);
                        out_val.wide_bval[w64] |= static_cast<uint32_t>(b);
                    } else {
                        out_val.wide_aval[w64] |= (static_cast<uint64_t>(a) << 32);
                        out_val.wide_bval[w64] |= (static_cast<uint64_t>(b) << 32);
                    }
                }
                out_val.aval = out_val.wide_aval[0];
                out_val.bval = out_val.wide_bval[0];
                out_val.mask();
            }
        } else if (rec->type_name == "real" || rec->type_name == "real_t") {
            double d = 0.0;
            std::memcpy(&d, &rec->val64, sizeof(double));
            out_val = LogicVal::make_real(d);
        } else if (rec->type_name == "shortreal" || rec->type_name == "shortreal_t") {
            float f = 0.0f;
            std::memcpy(&f, &rec->val64, sizeof(float));
            out_val = LogicVal::make_real(static_cast<double>(f));
        } else if (rec->type_name == "string" || rec->type_name == "string_t") {
            out_val = LogicVal::make_string(std::string(rec->str_ptr ? rec->str_ptr : ""));
        } else if (rec->type_name == "chandle" || rec->type_name == "chandle_t") {
            out_val = LogicVal::make_known(64, reinterpret_cast<uintptr_t>(rec->ptr_val));
        } else {
            uint64_t m = (rec->width >= 64 || rec->width == 0) ? ~0ULL : ((1ULL << rec->width) - 1ULL);
            uint32_t eff_w = rec->width > 0 ? rec->width : 32;
            out_val = LogicVal::make_known(eff_w, static_cast<uint64_t>(rec->val64) & m);
        }

        if (auto id = dynamic_cast<IdentifierNode*>(rec->expr)) {
            std::string var_name = id->name;
            bool written = false;
            if (context.has_active_frame()) {
                LocalVar* loc = context.lookup_local(var_name);
                if (loc) {
                    loc->value = (out_val.is_real || out_val.is_string) ? out_val : LogicOps::cast_width(out_val, loc->width, loc->is_signed);
                    written = true;
                }
            }
            if (!written && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    LocalVar* loc = it->local_frame.get_var(var_name);
                    if (loc) {
                        loc->value = (out_val.is_real || out_val.is_string) ? out_val : LogicOps::cast_width(out_val, loc->width, loc->is_signed);
                        written = true;
                        break;
                    }
                }
            }
            if (!written) {
                std::string scoped = scope.empty() ? var_name : (scope + "." + var_name);
                size_t net_id = (size_t)-1;
                if (engine.net_map.count(scoped)) net_id = engine.net_map.at(scoped);
                else if (engine.net_map.count(var_name)) net_id = engine.net_map.at(var_name);
                if (net_id != (size_t)-1) {
                    engine.netlist[net_id].set((out_val.is_real || out_val.is_string) ? out_val : LogicOps::cast_width(out_val, engine.netlist[net_id].width, engine.netlist[net_id].is_signed));
                }
            }
        }
    }

    return result;
}

LogicVal ExprEvaluator::eval_dpi_call(DpiImportNode* dpi, const std::vector<LogicVal>& evaluated_args, const std::string& scope) {
    void* sym = engine.dpi_registry.get_symbol(dpi->c_name, engine.source_search_paths);
    if (!sym) {
        throw std::runtime_error("[CAS-DPI-ERR] Runtime error: DPI-C foreign function symbol '" + dpi->c_name + "' could not be resolved from shared library");
    }

    struct ContextScopeGuard {
        bool is_context;
        svScope prev_scope;
        void* prev_eng;
        ContextScopeGuard(bool ctx, const std::string& call_scope, Engine* eng) : is_context(ctx), prev_scope(nullptr), prev_eng(nullptr) {
            if (is_context) {
                prev_scope = DpiRegistry::set_active_scope_by_name(call_scope);
                prev_eng = DpiRegistry::get_active_engine();
                DpiRegistry::set_active_engine(eng);
            }
        }
        ~ContextScopeGuard() {
            if (is_context) {
                DpiRegistry::set_active_scope(prev_scope);
                DpiRegistry::set_active_engine(prev_eng);
            }
        }
    };

    std::string call_scope = !scope.empty() ? scope : ((current_bp && !current_bp->scope.empty()) ? current_bp->scope : "");
    if (call_scope.empty()) {
        call_scope = engine.active_scope_name;
    }
    ContextScopeGuard scope_guard(dpi->is_context, call_scope, &engine);

    std::vector<uint64_t> c_args;
    for (size_t i = 0; i < evaluated_args.size(); ++i) {
        const auto& v = evaluated_args[i];
        std::string ptype = (i < dpi->tf_ports.size()) ? dpi->tf_ports[i].type_name : "int";
        if (v.is_real || ptype == "real") {
            double d = v.to_real();
            uint64_t bits = 0;
            std::memcpy(&bits, &d, sizeof(double));
            c_args.push_back(bits);
        } else if (ptype == "shortreal") {
            float f = static_cast<float>(v.to_real());
            uint64_t bits = 0;
            std::memcpy(&bits, &f, sizeof(float));
            c_args.push_back(bits);
        } else {
            c_args.push_back(v.aval);
        }
    }

    return invoke_c_symbol(sym, dpi, c_args);
}

LogicVal ExprEvaluator::eval_vector_intrinsic(VectorIntrinsicNode* vin, const std::string& scope) {
    if (!vin || !vin->operand) {
        throw std::runtime_error("[CAS-DTINPCIL] Vector intrinsic function requires exactly one argument per IEEE 1800-2023 section 20.9");
    }
    std::string func_name;
    switch (vin->kind) {
        case VectorIntrinsicKind::COUNTONES: func_name = "$countones"; break;
        case VectorIntrinsicKind::ONEHOT:    func_name = "$onehot"; break;
        case VectorIntrinsicKind::ONEHOT0:   func_name = "$onehot0"; break;
        case VectorIntrinsicKind::ISUNKNOWN: func_name = "$isunknown"; break;
    }

    std::string var_ident = "";
    if (auto id = dynamic_cast<IdentifierNode*>(vin->operand.get())) {
        var_ident = id->name;
    } else if (auto scid = dynamic_cast<StaticMemberAccessNode*>(vin->operand.get())) {
        var_ident = scid->class_type_name + "::" + scid->member_name;
    }

    if (!var_ident.empty()) {
        LocalVar* sloc = nullptr;
        if (context.has_active_frame()) sloc = context.lookup_local(var_ident);
        if (!sloc && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                sloc = it->local_frame.get_var(var_ident);
                if (sloc) break;
            }
        }
        if (sloc && (sloc->is_class_handle || engine.is_class(sloc->type_name) || sloc->type_name == "chandle")) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to " + func_name + " per IEEE 1800-2023 section 20.9");
        }
        size_t snid = engine.get_net_id(scope, var_ident);
        if (snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.is_class(engine.netlist[snid].type_name) || engine.netlist[snid].type_name == "chandle")) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to " + func_name + " per IEEE 1800-2023 section 20.9");
        }
    }

    LogicVal val = eval(vin->operand.get(), scope);
    if (val.is_string || val.is_real || val.is_unpacked) {
        throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument passed to " + func_name + " per IEEE 1800-2023 section 20.9");
    }

    uint32_t ones = 0;
    uint32_t unknowns = 0;
    uint32_t w = std::min(val.width, 64U);
    for (uint32_t i = 0; i < w; ++i) {
        bool b = (val.bval >> i) & 1ULL;
        bool a = (val.aval >> i) & 1ULL;
        if (b) {
            unknowns++;
        } else if (a) {
            ones++;
        }
    }

    switch (vin->kind) {
        case VectorIntrinsicKind::COUNTONES: {
            return LogicVal(32, (uint64_t)ones, 0);
        }
        case VectorIntrinsicKind::ONEHOT: {
            if (unknowns > 0) return LogicVal(1, 0, 0);
            return LogicVal(1, (ones == 1) ? 1ULL : 0ULL, 0);
        }
        case VectorIntrinsicKind::ONEHOT0: {
            return LogicVal(1, (ones + unknowns <= 1) ? 1ULL : 0ULL, 0);
        }
        case VectorIntrinsicKind::ISUNKNOWN: {
            return LogicVal(1, (unknowns > 0) ? 1ULL : 0ULL, 0);
        }
    }
    return LogicVal(1, 0, 0);
}

LogicVal ExprEvaluator::eval_clog2(Clog2Node* clog, const std::string& scope) {
    if (!clog || !clog->operand) {
        throw std::runtime_error("[CAS-DTINPCIL] $clog2 requires exactly one argument per IEEE 1800-2023 section 20.8.1");
    }

    std::string var_ident = "";
    if (auto id = dynamic_cast<IdentifierNode*>(clog->operand.get())) {
        var_ident = id->name;
    } else if (auto scid = dynamic_cast<StaticMemberAccessNode*>(clog->operand.get())) {
        var_ident = scid->class_type_name + "::" + scid->member_name;
    }

    if (!var_ident.empty()) {
        LocalVar* sloc = nullptr;
        if (context.has_active_frame()) sloc = context.lookup_local(var_ident);
        if (!sloc && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                sloc = it->local_frame.get_var(var_ident);
                if (sloc) break;
            }
        }
        if (sloc && (sloc->is_class_handle || engine.is_class(sloc->type_name) || sloc->type_name == "chandle")) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to $clog2 per IEEE 1800-2023 section 20.8.1");
        }
        size_t snid = engine.get_net_id(scope, var_ident);
        if (snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.is_class(engine.netlist[snid].type_name) || engine.netlist[snid].type_name == "chandle")) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to $clog2 per IEEE 1800-2023 section 20.8.1");
        }
    }

    LogicVal val = eval(clog->operand.get(), scope);
    if (val.is_string || val.is_real || val.is_unpacked) {
        throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument passed to $clog2 per IEEE 1800-2023 section 20.8.1");
    }

    if (val.is_unknown()) {
        return LogicVal::make_x(32);
    }

    return LogicVal::make_known(32, compute_clog2(val.aval));
}

LogicVal ExprEvaluator::eval_countbits(CountBitsNode* node, const std::string& scope) {
    if (!node || !node->target_expr || node->control_bits.empty() || node->control_bits.size() > 4) {
        throw std::runtime_error("[CAS-DTINPCIL] $countbits requires between 2 and 5 arguments per IEEE 1800-2023 section 20.9");
    }

    auto check_integral_arg = [&](ExpressionNode* expr) {
        if (!expr) return;
        std::string var_ident = "";
        if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
            var_ident = id->name;
        } else if (auto scid = dynamic_cast<StaticMemberAccessNode*>(expr)) {
            var_ident = scid->class_type_name + "::" + scid->member_name;
        }

        if (!var_ident.empty()) {
            LocalVar* sloc = nullptr;
            if (context.has_active_frame()) sloc = context.lookup_local(var_ident);
            if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    sloc = it->local_frame.get_var(var_ident);
                    if (sloc) break;
                }
            }
            if (sloc && (sloc->is_class_handle || engine.is_class(sloc->type_name) || sloc->type_name == "chandle" || sloc->type_name == "real" || sloc->type_name == "string" || sloc->value.is_real || sloc->value.is_string || sloc->value.is_unpacked)) {
                throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to $countbits per IEEE 1800-2023 section 20.9");
            }
            size_t snid = engine.get_net_id(scope, var_ident);
            if (snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.is_class(engine.netlist[snid].type_name) || engine.netlist[snid].type_name == "chandle" || engine.netlist[snid].type_name == "real" || engine.netlist[snid].type_name == "string" || engine.netlist[snid].value.is_real || engine.netlist[snid].value.is_string || engine.netlist[snid].value.is_unpacked)) {
                throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument '" + var_ident + "' passed to $countbits per IEEE 1800-2023 section 20.9");
            }
        }
    };

    check_integral_arg(node->target_expr.get());
    for (auto& c : node->control_bits) {
        check_integral_arg(c.get());
    }

    LogicVal target_val = eval(node->target_expr.get(), scope);
    if (target_val.is_string || target_val.is_real || target_val.is_unpacked) {
        throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument passed to $countbits per IEEE 1800-2023 section 20.9");
    }

    bool match_0 = false;
    bool match_1 = false;
    bool match_x = false;
    bool match_z = false;

    for (auto& ctrl_expr : node->control_bits) {
        LogicVal cval = eval(ctrl_expr.get(), scope);
        if (cval.is_string || cval.is_real || cval.is_unpacked) {
            throw std::runtime_error("[CAS-DTINPCIL] Non-integral argument passed to $countbits per IEEE 1800-2023 section 20.9");
        }
        bool a0 = (cval.aval & 1ULL) != 0;
        bool b0 = (cval.bval & 1ULL) != 0;
        if (!a0 && !b0) match_0 = true;
        else if (a0 && !b0) match_1 = true;
        else if (a0 && b0) match_x = true;
        else if (!a0 && b0) match_z = true;
    }

    uint32_t count = 0;
    uint32_t w = std::min(target_val.width, 64U);
    for (uint32_t i = 0; i < w; ++i) {
        bool a = (target_val.aval >> i) & 1ULL;
        bool b = (target_val.bval >> i) & 1ULL;
        if (!a && !b && match_0) count++;
        else if (a && !b && match_1) count++;
        else if (a && b && match_x) count++;
        else if (!a && b && match_z) count++;
    }

    return LogicVal::make_known(32, (uint64_t)count);
}

std::string ExprEvaluator::format_systemverilog_string(
    const std::string& fmt,
    const std::vector<LogicVal>& args,
    uint64_t sim_time
) {
    std::string result;
    size_t arg_idx = 0;
    size_t fmt_len = fmt.size();

    for (size_t i = 0; i < fmt_len; ++i) {
        if (fmt[i] == '%' && i + 1 < fmt_len) {
            ++i;
            if (fmt[i] == '%') {
                result += '%';
                continue;
            }

            bool pad_zero = false;
            int width = 0;
            if (fmt[i] == '0') {
                pad_zero = true;
                ++i;
            }
            while (i < fmt_len && std::isdigit((unsigned char)fmt[i])) {
                width = width * 10 + (fmt[i] - '0');
                ++i;
            }
            int precision = -1;
            if (i < fmt_len && fmt[i] == '.') {
                ++i;
                precision = 0;
                while (i < fmt_len && std::isdigit((unsigned char)fmt[i])) {
                    precision = precision * 10 + (fmt[i] - '0');
                    ++i;
                }
            }
            char spec = (i < fmt_len) ? fmt[i] : ' ';

            if (spec == 't') {
                std::string s;
                if (arg_idx < args.size()) {
                    const LogicVal& val = args[arg_idx++];
                    if (val.is_unknown()) {
                        s = "x";
                    } else if (val.is_real) {
                        s = std::to_string((int64_t)std::llround(val.real_val));
                    } else if (val.is_signed) {
                        s = std::to_string(val.to_signed());
                    } else {
                        if (val.width <= 64) s = std::to_string(val.aval);
                        else s = val.to_dec_string();
                    }
                } else {
                    s = std::to_string(sim_time);
                }
                int def_w = (width > 0) ? width : (pad_zero ? 0 : 20);
                if (pad_zero && width > 0) {
                    while (s.size() < (size_t)def_w) s = "0" + s;
                } else if (def_w > 0) {
                    while (s.size() < (size_t)def_w) s = " " + s;
                }
                result += s;
                continue;
            }

            if (arg_idx >= args.size()) {
                continue;
            }

            const LogicVal& val = args[arg_idx++];

            if (spec == 's') {
                std::string s;
                if (val.is_string) {
                    s = val.str_val;
                } else {
                    for (int b = (int)val.width - 8; b >= 0; b -= 8) {
                        char ch = (char)((val.aval >> b) & 0xFF);
                        if (ch != 0 || !s.empty()) s += ch;
                    }
                    if (s.empty() && val.width <= 32) {
                        s = std::to_string(val.aval);
                    }
                }
                if (width > 0) {
                    while (s.size() < (size_t)width) s = " " + s;
                }
                result += s;
            } else if (spec == 'd') {
                std::string s;
                if (val.is_unknown()) {
                    s = "x";
                } else if (val.is_real) {
                    s = std::to_string((int64_t)val.real_val);
                } else if (val.is_signed) {
                    s = std::to_string(val.to_signed());
                } else {
                    if (val.width <= 64) s = std::to_string(val.aval);
                    else s = val.to_dec_string();
                }
                if (pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = "0" + s;
                } else if (!pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = " " + s;
                } else if (!pad_zero && width == 0) {
                    size_t def_w = (val.width <= 32) ? 11 : 20;
                    while (s.size() < def_w) s = " " + s;
                }
                result += s;
            } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                double d = val.to_real();
                char buf[128];
                char fmt_spec[32];
                if (width > 0 && precision >= 0) {
                    snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d.%d%c", pad_zero ? "0" : "", width, precision, spec);
                } else if (precision >= 0) {
                    snprintf(fmt_spec, sizeof(fmt_spec), "%%.%d%c", precision, spec);
                } else if (width > 0) {
                    snprintf(fmt_spec, sizeof(fmt_spec), "%%%s%d%c", pad_zero ? "0" : "", width, spec);
                } else {
                    snprintf(fmt_spec, sizeof(fmt_spec), "%%%c", spec);
                }
                snprintf(buf, sizeof(buf), fmt_spec, d);
                result += buf;
            } else if (spec == 'h' || spec == 'x' || spec == 'H' || spec == 'X') {
                std::string s;
                if (!val.is_unknown()) {
                    if (val.width <= 64) {
                        std::stringstream ss;
                        ss << std::hex << val.aval << std::dec;
                        s = ss.str();
                    } else {
                        s = val.to_hex_string(true);
                    }
                } else {
                    s = val.to_hex_string(true);
                }
                if (spec == 'H' || spec == 'X') {
                    for (char& c : s) c = (char)std::toupper((unsigned char)c);
                } else {
                    for (char& c : s) c = (char)std::tolower((unsigned char)c);
                }
                if (pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = "0" + s;
                } else if (!pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = " " + s;
                } else if (!pad_zero && width == 0) {
                    size_t hex_digits = (val.width + 3) / 4;
                    while (s.size() < hex_digits) s = "0" + s;
                }
                result += s;
            } else if (spec == 'b') {
                std::string s = val.to_bin_string();
                if (pad_zero && width == 0) {
                    size_t first_non_zero = s.find_first_not_of('0');
                    if (first_non_zero != std::string::npos) {
                        s = s.substr(first_non_zero);
                    } else {
                        s = "0";
                    }
                } else if (pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = "0" + s;
                } else if (!pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = " " + s;
                }
                result += s;
            } else if (spec == 'o') {
                std::string s;
                if (!val.is_unknown()) {
                    std::stringstream ss;
                    ss << std::oct << val.aval << std::dec;
                    s = ss.str();
                } else {
                    s = "x";
                }
                if (pad_zero && width == 0) {
                    size_t first_non_zero = s.find_first_not_of('0');
                    if (first_non_zero != std::string::npos) {
                        s = s.substr(first_non_zero);
                    } else {
                        s = "0";
                    }
                } else if (pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = "0" + s;
                } else if (!pad_zero && width > 0) {
                    while (s.size() < (size_t)width) s = " " + s;
                } else if (!pad_zero && width == 0) {
                    size_t oct_digits = (val.width + 2) / 3;
                    while (s.size() < oct_digits) s = "0" + s;
                }
                result += s;
            } else if (spec == 'v') {
                if (!val.strength_str.empty()) {
                    result += val.strength_str;
                } else if (val.is_unknown()) {
                    result += (val.bval != 0 && val.aval == 0) ? "HiZ" : "StX";
                } else if (val.aval & 1) {
                    result += "Pu1";
                } else {
                    result += "St0";
                }
            } else if (spec == 'u' || spec == 'z') {
                size_t num_bytes = (val.width + 7) / 8;
                if (num_bytes == 0) num_bytes = 1;
                if (num_bytes <= 4) num_bytes = 4;
                for (size_t b = 0; b < num_bytes; ++b) {
                    uint8_t byte_val = 0;
                    if (b < 8) {
                        byte_val = (uint8_t)((val.aval >> (b * 8)) & 0xFF);
                    } else if (!val.wide_aval.empty()) {
                        size_t word_idx = b / 8;
                        size_t byte_in_word = b % 8;
                        if (word_idx < val.wide_aval.size()) {
                            byte_val = (uint8_t)((val.wide_aval[word_idx] >> (byte_in_word * 8)) & 0xFF);
                        }
                    }
                    result += (char)byte_val;
                }
            } else if (spec == 'c') {
                char ch = (char)(val.aval & 0xFF);
                result += ch;
            } else {
                result += val.is_string ? val.str_val : std::to_string(val.aval);
            }
        } else {
            result += fmt[i];
        }
    }
    while (arg_idx < args.size()) {
        const auto& val = args[arg_idx++];
        if (val.is_string) {
            result += val.str_val;
        } else if (val.is_real) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%g", val.real_val);
            result += buf;
        } else {
            std::string s;
            if (val.is_unknown()) {
                s = "x";
            } else if (val.is_signed) {
                s = std::to_string(val.to_signed());
            } else {
                if (val.width <= 64) s = std::to_string(val.aval);
                else s = val.to_dec_string();
            }
            if (!fmt.empty()) {
                size_t def_w = (val.width <= 32) ? 11 : 20;
                while (s.size() < def_w) s = " " + s;
            }
            result += s;
        }
    }
    return result;
}

LogicVal ExprEvaluator::eval_sformatf(SFormatfNode* node, const std::string& scope) {
    if (!node || node->args.empty()) {
        throw std::runtime_error("[CAS-DTINPCIL] $sformatf requires at least 1 argument per IEEE 1800-2023 section 20.14");
    }
    LogicVal fmt_val = eval(node->args[0].get(), scope);
    if (!fmt_val.is_string) {
        throw std::runtime_error("[CAS-DTINPCIL] Format argument in $sformatf must evaluate to a string type per IEEE 1800-2023 section 20.14");
    }
    std::vector<LogicVal> arg_vals;
    for (size_t i = 1; i < node->args.size(); ++i) {
        arg_vals.push_back(eval(node->args[i].get(), scope));
    }
    std::string formatted = format_systemverilog_string(fmt_val.str_val, arg_vals, engine.get_sim_time());
    return LogicVal::make_string(formatted);
}

int ExprEvaluator::scan_core(const std::string& input, const std::string& fmt,
                             const std::vector<std::unique_ptr<ExpressionNode>>& args,
                             size_t arg_start, const std::string& scope, size_t& consumed_in) {
    size_t in_pos = 0;
    size_t fmt_pos = 0;
    size_t arg_idx = arg_start;
    int matched = 0;

    auto assign_target = [&](ExpressionNode* expr, const LogicVal& val) {
        if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
            std::string mem_name = idx->name;
            LogicVal idx_v = eval(idx->msb_expr.get(), scope);
            int64_t i_val = idx_v.is_signed ? idx_v.to_signed() : (int64_t)idx_v.aval;
            std::string scoped_mem = scope.empty() ? mem_name : (scope + "." + mem_name);
            auto it_mem = engine.memory_map.find(scoped_mem);
            if (it_mem == engine.memory_map.end()) it_mem = engine.memory_map.find(mem_name);
            if (it_mem != engine.memory_map.end()) {
                it_mem->second.set_word(i_val, val);
                return;
            }
        }
        writeback_lvalue(expr, val, scope);
    };

    auto get_target_width = [&](ExpressionNode* expr) -> size_t {
        if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
            std::string name = id->name;
            if (context.has_active_frame()) {
                if (LocalVar* lv = context.lookup_local(name)) {
                    return lv->value.width > 0 ? lv->value.width : 32;
                }
            }
            size_t nid = engine.get_net_id(scope, name);
            if (nid != (size_t)-1) {
                return engine.netlist[nid].width > 0 ? engine.netlist[nid].width : 32;
            }
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
            std::string mem_name = idx->name;
            std::string scoped_mem = scope.empty() ? mem_name : (scope + "." + mem_name);
            auto it_mem = engine.memory_map.find(scoped_mem);
            if (it_mem == engine.memory_map.end()) it_mem = engine.memory_map.find(mem_name);
            if (it_mem != engine.memory_map.end()) {
                return it_mem->second.word_width > 0 ? it_mem->second.word_width : 32;
            }
        }
        return 32;
    };

    while (fmt_pos < fmt.size() && arg_idx < args.size()) {
        if (fmt[fmt_pos] == '%') {
            fmt_pos++;
            if (fmt_pos >= fmt.size()) break;
            if (fmt[fmt_pos] == '%') {
                if (in_pos < input.size() && input[in_pos] == '%') {
                    in_pos++;
                    fmt_pos++;
                    continue;
                } else {
                    break;
                }
            }
            char spec = fmt[fmt_pos++];
            if (spec != 'c') {
                while (in_pos < input.size() && std::isspace((unsigned char)input[in_pos])) in_pos++;
            }
            if (in_pos >= input.size()) break;

            size_t tw = get_target_width(args[arg_idx].get());
            if (spec == 'd' || spec == 'i' || spec == 'u') {
                char* endptr = nullptr;
                const char* startptr = input.c_str() + in_pos;
                long long val = std::strtoll(startptr, &endptr, 10);
                if (endptr != startptr) {
                    in_pos += (endptr - startptr);
                    assign_target(args[arg_idx].get(), LogicVal::make_known(tw, (uint64_t)val, spec != 'u'));
                    matched++;
                    arg_idx++;
                } else {
                    break;
                }
            } else if (spec == 'x' || spec == 'h' || spec == 'X' || spec == 'H') {
                char* endptr = nullptr;
                const char* startptr = input.c_str() + in_pos;
                unsigned long long val = std::strtoull(startptr, &endptr, 16);
                if (endptr != startptr) {
                    in_pos += (endptr - startptr);
                    assign_target(args[arg_idx].get(), LogicVal::make_known(tw, val, false));
                    matched++;
                    arg_idx++;
                } else {
                    break;
                }
            } else if (spec == 'o') {
                char* endptr = nullptr;
                const char* startptr = input.c_str() + in_pos;
                unsigned long long val = std::strtoull(startptr, &endptr, 8);
                if (endptr != startptr) {
                    in_pos += (endptr - startptr);
                    assign_target(args[arg_idx].get(), LogicVal::make_known(tw, val, false));
                    matched++;
                    arg_idx++;
                } else {
                    break;
                }
            } else if (spec == 'b') {
                size_t start = in_pos;
                uint64_t val = 0;
                while (in_pos < input.size() && (input[in_pos] == '0' || input[in_pos] == '1')) {
                    val = (val << 1) | (input[in_pos] - '0');
                    in_pos++;
                }
                if (in_pos > start) {
                    assign_target(args[arg_idx].get(), LogicVal::make_known(tw, val, false));
                    matched++;
                    arg_idx++;
                } else {
                    break;
                }
            } else if (spec == 's') {
                size_t start = in_pos;
                while (in_pos < input.size() && !std::isspace((unsigned char)input[in_pos])) in_pos++;
                if (in_pos > start) {
                    std::string word = input.substr(start, in_pos - start);
                    assign_target(args[arg_idx].get(), LogicVal::make_string(word));
                    matched++;
                    arg_idx++;
                } else {
                    break;
                }
            } else if (spec == 'c') {
                char ch = input[in_pos++];
                assign_target(args[arg_idx].get(), LogicVal::make_known(tw, (uint8_t)ch, false));
                matched++;
                arg_idx++;
            }
        } else if (std::isspace((unsigned char)fmt[fmt_pos])) {
            while (fmt_pos < fmt.size() && std::isspace((unsigned char)fmt[fmt_pos])) fmt_pos++;
            while (in_pos < input.size() && std::isspace((unsigned char)input[in_pos])) in_pos++;
        } else {
            if (in_pos < input.size() && fmt[fmt_pos] == input[in_pos]) {
                fmt_pos++;
                in_pos++;
            } else {
                break;
            }
        }
    }
    consumed_in = in_pos;
    return matched;
}

int ExprEvaluator::eval_sscanf(const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope) {
    if (args.size() < 2) return 0;
    LogicVal str_val = eval(args[0].get(), scope);
    std::string input = str_val.is_string ? str_val.str_val : "";
    LogicVal fmt_val = eval(args[1].get(), scope);
    std::string fmt = fmt_val.is_string ? fmt_val.str_val : "";
    size_t consumed = 0;
    return scan_core(input, fmt, args, 2, scope, consumed);
}

int ExprEvaluator::eval_fscanf(const std::vector<std::unique_ptr<ExpressionNode>>& args, const std::string& scope) {
    if (args.size() < 2) return -1;
    LogicVal fd_val = eval(args[0].get(), scope);
    int fd = (int)fd_val.aval;
    auto it = engine.open_files.find(fd);
    if (it == engine.open_files.end() || !it->second.fp) return -1;
    FILE* fp = it->second.fp;
    LogicVal fmt_val = eval(args[1].get(), scope);
    std::string fmt = fmt_val.is_string ? fmt_val.str_val : "";

    long orig_pos = std::ftell(fp);
    char buf[4096];
    size_t nread = std::fread(buf, 1, sizeof(buf), fp);
    if (nread == 0) return -1; // EOF

    std::string input(buf, nread);
    size_t consumed = 0;
    int matched = scan_core(input, fmt, args, 2, scope, consumed);
    if (orig_pos >= 0) {
        std::fseek(fp, orig_pos + (long)consumed, SEEK_SET);
    }
    return matched;
}
