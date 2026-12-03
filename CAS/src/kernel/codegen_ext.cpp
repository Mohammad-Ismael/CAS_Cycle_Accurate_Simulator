#include "kernel/codegen_ext.hpp"
#include "kernel/bytecode.hpp"
#include "kernel/elaborator.hpp"
#include "engine.hpp"
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace cas_codegen_ext {

static std::string hex_u64(uint64_t v) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << v << "ULL";
    return oss.str();
}

static std::string mask_u64_str(uint32_t w) {
    if (w == 0) return "0ULL";
    if (w >= 64) return "~0ULL";
    return hex_u64((1ULL << w) - 1ULL);
}

void emit_ext_helpers(std::ostream& out) {
    out << "typedef void (*Native4StateEvalFn)(uint64_t* __restrict, uint64_t* __restrict);\n";
    out << "typedef void (*NativeWideEvalFn)(const uint64_t* __restrict, const uint64_t* __restrict, uint64_t* __restrict, uint64_t* __restrict);\n\n";

    out << "struct Cas4s { uint64_t a; uint64_t b; };\n";
    out << "struct CasWide { uint64_t a[8]; uint64_t b[8]; };\n\n";

    out << "static inline Cas4s cas_4s_mask(Cas4s v, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((w == 0U) ? 0ULL : ((1ULL << w) - 1ULL));\n";
    out << "    return {v.a & m, v.b & m};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_not(Cas4s v, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    return {(~v.a | v.b) & m, v.b & m};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_and(Cas4s x, Cas4s y, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t o0 = (~x.a & ~x.b) | (~y.a & ~y.b);\n";
    out << "    uint64_t o1 = (x.a & ~x.b) & (y.a & ~y.b);\n";
    out << "    uint64_t b = ~(o0 | o1) & m;\n";
    out << "    return {(o1 | b) & m, b};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_or(Cas4s x, Cas4s y, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t o1 = (x.a & ~x.b) | (y.a & ~y.b);\n";
    out << "    uint64_t o0 = (~x.a & ~x.b) & (~y.a & ~y.b);\n";
    out << "    uint64_t b = ~(o0 | o1) & m;\n";
    out << "    return {(o1 | b) & m, b};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_xor(Cas4s x, Cas4s y, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t b = (x.b | y.b) & m;\n";
    out << "    return {((x.a ^ y.a) | b) & m, b};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_logic_not(Cas4s x) {\n";
    out << "    if ((x.a & ~x.b) != 0ULL) return {0ULL, 0ULL};\n";
    out << "    if (x.b != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {1ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_logic_and(Cas4s x, Cas4s y) {\n";
    out << "    bool x0 = (x.b == 0ULL && x.a == 0ULL), y0 = (y.b == 0ULL && y.a == 0ULL);\n";
    out << "    if (x0 || y0) return {0ULL, 0ULL};\n";
    out << "    if ((x.a & ~x.b) != 0ULL && (y.a & ~y.b) != 0ULL) return {1ULL, 0ULL};\n";
    out << "    return {1ULL, 1ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_logic_or(Cas4s x, Cas4s y) {\n";
    out << "    if ((x.a & ~x.b) != 0ULL || (y.a & ~y.b) != 0ULL) return {1ULL, 0ULL};\n";
    out << "    if (x.b == 0ULL && x.a == 0ULL && y.b == 0ULL && y.a == 0ULL) return {0ULL, 0ULL};\n";
    out << "    return {1ULL, 1ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_eq(Cas4s x, Cas4s y) {\n";
    out << "    if ((x.b | y.b) != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {(x.a == y.a) ? 1ULL : 0ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_ne(Cas4s x, Cas4s y) {\n";
    out << "    if ((x.b | y.b) != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {(x.a != y.a) ? 1ULL : 0ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_casez_eq(Cas4s x, Cas4s y, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t care = ~((~x.a & x.b) | (~y.a & y.b)) & m;\n";
    out << "    bool eq = ((x.a & care) == (y.a & care)) && ((x.b & care) == (y.b & care));\n";
    out << "    return {eq ? 1ULL : 0ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_casex_eq(Cas4s x, Cas4s y, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    uint64_t care = ~(x.b | y.b) & m;\n";
    out << "    bool eq = ((x.a & care) == (y.a & care));\n";
    out << "    return {eq ? 1ULL : 0ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_mux(Cas4s c, Cas4s t, Cas4s f, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    if ((c.a & ~c.b) != 0ULL) return {t.a & m, t.b & m};\n";
    out << "    if (c.b == 0ULL && c.a == 0ULL) return {f.a & m, f.b & m};\n";
    out << "    uint64_t s0 = (~t.a & ~t.b) & (~f.a & ~f.b);\n";
    out << "    uint64_t s1 = (t.a & ~t.b) & (f.a & ~f.b);\n";
    out << "    uint64_t b = ~(s0 | s1) & m;\n";
    out << "    return {(s1 | b) & m, b};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_slice(Cas4s v, uint32_t lsb, uint32_t sw) {\n";
    out << "    if (lsb >= 64U) return {0ULL, 0ULL};\n";
    out << "    uint64_t m = (sw >= 64U) ? ~0ULL : ((1ULL << sw) - 1ULL);\n";
    out << "    return {(v.a >> lsb) & m, (v.b >> lsb) & m};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_concat(Cas4s hi, Cas4s lo, uint32_t lo_w, uint32_t tot_w) {\n";
    out << "    uint64_t lm = (lo_w >= 64U) ? ~0ULL : ((1ULL << lo_w) - 1ULL);\n";
    out << "    uint64_t tm = (tot_w >= 64U) ? ~0ULL : ((1ULL << tot_w) - 1ULL);\n";
    out << "    uint64_t a = (lo_w >= 64U) ? (lo.a & lm) : (((hi.a << lo_w) | (lo.a & lm)) & tm);\n";
    out << "    uint64_t b = (lo_w >= 64U) ? (lo.b & lm) : (((hi.b << lo_w) | (lo.b & lm)) & tm);\n";
    out << "    return {a, b};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_replicate(Cas4s v, uint32_t uw, uint32_t cnt) {\n";
    out << "    uint64_t um = (uw >= 64U) ? ~0ULL : ((1ULL << uw) - 1ULL);\n";
    out << "    uint64_t ua = v.a & um, ub = v.b & um, ra = 0ULL, rb = 0ULL;\n";
    out << "    for (uint32_t i = 0; i < cnt; ++i) { ra = (ra << uw) | ua; rb = (rb << uw) | ub; }\n";
    out << "    return {ra, rb};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_red_and(Cas4s v, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    if ((~v.a & ~v.b & m) != 0ULL) return {0ULL, 0ULL};\n";
    out << "    if ((v.b & m) != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {1ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_red_or(Cas4s v, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    if ((v.a & ~v.b & m) != 0ULL) return {1ULL, 0ULL};\n";
    out << "    if ((v.b & m) != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {0ULL, 0ULL};\n";
    out << "}\n";
    out << "static inline Cas4s cas_4s_red_xor(Cas4s v, uint32_t w) {\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "    if ((v.b & m) != 0ULL) return {1ULL, 1ULL};\n";
    out << "    return {static_cast<uint64_t>(__builtin_parityll(v.a & m)), 0ULL};\n";
    out << "}\n";
    out << "static inline bool cas_dyn_slice_lsb(uint64_t idx_val, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64, int64_t& out_lsb);\n";
    out << "static inline Cas4s cas_4s_dyn_slice(Cas4s v, uint32_t vw, Cas4s idx, uint32_t idx_w, uint32_t sw, uint32_t flags, uint64_t imm64) {\n";
    out << "    uint64_t m = (sw >= 64U) ? ~0ULL : ((1ULL << sw) - 1ULL);\n";
    out << "    if (idx.b != 0ULL) return {m, m};\n";
    out << "    int64_t lsb = 0;\n";
    out << "    if (!cas_dyn_slice_lsb(idx.a, idx_w, sw, flags, imm64, lsb)) return {m, m};\n";
    out << "    if (lsb >= 64 || (uint64_t)lsb >= vw) return {m, m};\n";
    out << "    return {(v.a >> lsb) & m, (v.b >> lsb) & m};\n";
    out << "}\n\n";

    // Wide 65..512-bit helpers
    out << "static inline CasWide cas_wide_from_u64(uint64_t a, uint64_t b, uint32_t w) {\n";
    out << "    CasWide r{};\n";
    out << "    uint64_t m = (w >= 64U) ? ~0ULL : ((w == 0U) ? 0ULL : ((1ULL << w) - 1ULL));\n";
    out << "    r.a[0] = a & m; r.b[0] = b & m;\n";
    out << "    return r;\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_load(const uint64_t* na, const uint64_t* nb, const uint64_t* wa, const uint64_t* wb, uint32_t id, uint32_t w) {\n";
    out << "    if (w <= 64U) return cas_wide_from_u64(na[id], nb[id], w);\n";
    out << "    CasWide r{};\n";
    out << "    size_t nw = (w + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) { r.a[i] = wa[id * 8U + i]; r.b[i] = wb[id * 8U + i]; }\n";
    out << "    return r;\n";
    out << "}\n";
    out << "static inline void cas_wide_store(uint64_t* na, uint64_t* nb, uint64_t* wa, uint64_t* wb, uint32_t id, uint32_t w, const CasWide& v) {\n";
    out << "    if (w <= 64U) {\n";
    out << "        uint64_t m = (w >= 64U) ? ~0ULL : ((1ULL << w) - 1ULL);\n";
    out << "        na[id] = v.a[0] & m; nb[id] = v.b[0] & m;\n";
    out << "        return;\n";
    out << "    }\n";
    out << "    size_t nw = (w + 63U) / 64U;\n";
    out << "    uint32_t rem = w % 64U;\n";
    out << "    uint64_t lm = (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) {\n";
    out << "        uint64_t m = (i + 1 == nw) ? lm : ~0ULL;\n";
    out << "        wa[id * 8U + i] = v.a[i] & m; wb[id * 8U + i] = v.b[i] & m;\n";
    out << "    }\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_mask(CasWide v, uint32_t w) {\n";
    out << "    size_t nw = (w + 63U) / 64U;\n";
    out << "    uint32_t rem = w % 64U;\n";
    out << "    uint64_t lm = (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);\n";
    out << "    for (size_t i = 0; i < 8U; ++i) {\n";
    out << "        if (i >= nw) { v.a[i] = 0; v.b[i] = 0; }\n";
    out << "        else if (i + 1 == nw) { v.a[i] &= lm; v.b[i] &= lm; }\n";
    out << "    }\n";
    out << "    return v;\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_slice(const CasWide& v, uint32_t lsb, uint32_t sw) {\n";
    out << "    CasWide r{};\n";
    out << "    if (sw == 0U || lsb >= 512U) return r;\n";
    out << "    size_t ws = lsb / 64U; uint32_t bs = lsb % 64U;\n";
    out << "    size_t nw = (sw + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && (ws + i) < 8U; ++i) {\n";
    out << "        uint64_t a = v.a[ws + i] >> bs;\n";
    out << "        uint64_t b = v.b[ws + i] >> bs;\n";
    out << "        if (bs != 0U && (ws + i + 1U) < 8U) {\n";
    out << "            a |= (v.a[ws + i + 1U] << (64U - bs));\n";
    out << "            b |= (v.b[ws + i + 1U] << (64U - bs));\n";
    out << "        }\n";
    out << "        r.a[i] = a; r.b[i] = b;\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, sw);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_concat(const CasWide& hi, const CasWide& lo, uint32_t lo_w, uint32_t tot_w) {\n";
    out << "    CasWide r = cas_wide_mask(lo, lo_w);\n";
    out << "    size_t ws = lo_w / 64U; uint32_t bs = lo_w % 64U;\n";
    out << "    for (size_t i = 0; i < 8U && (ws + i) < 8U; ++i) {\n";
    out << "        if (bs == 0U) {\n";
    out << "            r.a[ws + i] = hi.a[i]; r.b[ws + i] = hi.b[i];\n";
    out << "        } else {\n";
    out << "            r.a[ws + i] |= (hi.a[i] << bs);\n";
    out << "            r.b[ws + i] |= (hi.b[i] << bs);\n";
    out << "            if (ws + i + 1U < 8U) {\n";
    out << "                r.a[ws + i + 1U] |= (hi.a[i] >> (64U - bs));\n";
    out << "                r.b[ws + i + 1U] |= (hi.b[i] >> (64U - bs));\n";
    out << "            }\n";
    out << "        }\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, tot_w);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_replicate(const CasWide& u, uint32_t uw, uint32_t cnt) {\n";
    out << "    CasWide r{};\n";
    out << "    uint32_t cur_w = 0;\n";
    out << "    for (uint32_t i = 0; i < cnt && cur_w + uw <= 512U; ++i) {\n";
    out << "        r = cas_wide_concat(u, r, cur_w, cur_w + uw);\n";
    out << "        cur_w += uw;\n";
    out << "    }\n";
    out << "    return r;\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_bitop(const CasWide& x, const CasWide& y, uint32_t w, int op) {\n";
    out << "    CasWide r{}; size_t nw = (w + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) {\n";
    out << "        Cas4s c = (op == 0) ? cas_4s_and({x.a[i], x.b[i]}, {y.a[i], y.b[i]}, 64U)\n";
    out << "                : (op == 1) ? cas_4s_or({x.a[i], x.b[i]}, {y.a[i], y.b[i]}, 64U)\n";
    out << "                            : cas_4s_xor({x.a[i], x.b[i]}, {y.a[i], y.b[i]}, 64U);\n";
    out << "        r.a[i] = c.a; r.b[i] = c.b;\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, w);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_not(const CasWide& x, uint32_t w) {\n";
    out << "    CasWide r{}; size_t nw = (w + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) {\n";
    out << "        Cas4s c = cas_4s_not({x.a[i], x.b[i]}, 64U);\n";
    out << "        r.a[i] = c.a; r.b[i] = c.b;\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, w);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_mux(const CasWide& c, const CasWide& t, const CasWide& f, uint32_t w) {\n";
    out << "    if ((c.a[0] & ~c.b[0]) != 0ULL) return cas_wide_mask(t, w);\n";
    out << "    if (c.b[0] == 0ULL && c.a[0] == 0ULL) return cas_wide_mask(f, w);\n";
    out << "    CasWide r{}; size_t nw = (w + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) {\n";
    out << "        Cas4s m = cas_4s_mux({1ULL, 1ULL}, {t.a[i], t.b[i]}, {f.a[i], f.b[i]}, 64U);\n";
    out << "        r.a[i] = m.a; r.b[i] = m.b;\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, w);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_eq(const CasWide& x, const CasWide& y, uint32_t w, bool is_ne) {\n";
    out << "    size_t nw = (w + 63U) / 64U;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) if ((x.b[i] | y.b[i]) != 0ULL) return cas_wide_from_u64(1ULL, 1ULL, 1U);\n";
    out << "    bool eq = true;\n";
    out << "    for (size_t i = 0; i < nw && i < 8U; ++i) if (x.a[i] != y.a[i]) { eq = false; break; }\n";
    out << "    return cas_wide_from_u64((is_ne ? !eq : eq) ? 1ULL : 0ULL, 0ULL, 1U);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_shl(const CasWide& x, uint32_t sh, uint32_t w) {\n";
    out << "    if (sh >= w || sh >= 512U) return CasWide{};\n";
    out << "    CasWide r{}; size_t ws = sh / 64U; uint32_t bs = sh % 64U;\n";
    out << "    for (size_t i = 0; i + ws < 8U; ++i) {\n";
    out << "        r.a[i + ws] |= (x.a[i] << bs); r.b[i + ws] |= (x.b[i] << bs);\n";
    out << "        if (bs != 0U && i + ws + 1U < 8U) { r.a[i + ws + 1U] |= (x.a[i] >> (64U - bs)); r.b[i + ws + 1U] |= (x.b[i] >> (64U - bs)); }\n";
    out << "    }\n";
    out << "    return cas_wide_mask(r, w);\n";
    out << "}\n";
    out << "static inline CasWide cas_wide_shr(const CasWide& x, uint32_t sh, uint32_t w) {\n";
    out << "    if (sh >= w || sh >= 512U) return CasWide{};\n";
    out << "    return cas_wide_slice(x, sh, w - sh);\n";
    out << "}\n\n";
}

struct Stack4sItem {
    std::string expr;
    uint32_t width;
    bool is_signed;
};

static bool eval_4s_opcode(const BytecodeInst& inst, std::vector<Stack4sItem>& stack,
                           size_t num_nets, const std::vector<Net>* netlist,
                           const char* aval_arr, const char* bval_arr) {
    switch (inst.op) {
        case Opcode::PUSH_CONST_U64: {
            uint32_t w = inst.arg0 ? inst.arg0 : 1;
            uint64_t m = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
            stack.push_back({"Cas4s{" + hex_u64(inst.imm64 & m) + ", 0ULL}", w, inst.arg1 != 0});
            return true;
        }
        case Opcode::PUSH_CONST_VAL: {
            uint32_t w = inst.arg0 ? inst.arg0 : (inst.imm_val.width ? inst.imm_val.width : 1);
            if (w > 64 || inst.imm_val.is_real || inst.imm_val.is_string) return false;
            uint64_t m = (w >= 64) ? ~0ULL : ((1ULL << w) - 1ULL);
            stack.push_back({"Cas4s{" + hex_u64(inst.imm_val.aval & m) + ", " + hex_u64(inst.imm_val.bval & m) + "}", w, inst.imm_val.is_signed});
            return true;
        }
        case Opcode::PUSH_NET_U64:
        case Opcode::PUSH_NET_VAL: {
            uint32_t nid = inst.arg0;
            if (nid >= num_nets) return false;
            uint32_t w = (netlist && nid < netlist->size()) ? (*netlist)[nid].width : inst.arg1;
            if (w > 64) return false;
            bool s = (netlist && nid < netlist->size()) ? (*netlist)[nid].is_signed : false;
            if (netlist && nid < netlist->size() && ((*netlist)[nid].type_name == "real" || (*netlist)[nid].type_name == "shortreal" || (*netlist)[nid].type_name == "string")) return false;
            std::string idx = std::to_string(nid);
            stack.push_back({"Cas4s{" + std::string(aval_arr) + "[" + idx + "], " + std::string(bval_arr) + "[" + idx + "]}", w, s});
            return true;
        }
        case Opcode::BIT_NOT: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_4s_not(" + a.expr + ", " + std::to_string(a.width) + "U)", a.width, a.is_signed});
            return true;
        }
        case Opcode::NOT: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_4s_logic_not(" + a.expr + ")", 1, false});
            return true;
        }
        case Opcode::RED_AND:
        case Opcode::RED_NAND: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            std::string e = "cas_4s_red_and(" + a.expr + ", " + std::to_string(a.width) + "U)";
            if (inst.op == Opcode::RED_NAND) e = "cas_4s_not(" + e + ", 1U)";
            stack.push_back({e, 1, false});
            return true;
        }
        case Opcode::RED_OR:
        case Opcode::RED_NOR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            std::string e = "cas_4s_red_or(" + a.expr + ", " + std::to_string(a.width) + "U)";
            if (inst.op == Opcode::RED_NOR) e = "cas_4s_not(" + e + ", 1U)";
            stack.push_back({e, 1, false});
            return true;
        }
        case Opcode::RED_XOR:
        case Opcode::RED_XNOR: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            std::string e = "cas_4s_red_xor(" + a.expr + ", " + std::to_string(a.width) + "U)";
            if (inst.op == Opcode::RED_XNOR) e = "cas_4s_not(" + e + ", 1U)";
            stack.push_back({e, 1, false});
            return true;
        }
        case Opcode::AND: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t rw = std::max(a.width, b.width);
            if (rw > 64) rw = 64;
            stack.push_back({"cas_4s_and(" + a.expr + ", " + b.expr + ", " + std::to_string(rw) + "U)", rw, false});
            return true;
        }
        case Opcode::OR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t rw = std::max(a.width, b.width);
            if (rw > 64) rw = 64;
            stack.push_back({"cas_4s_or(" + a.expr + ", " + b.expr + ", " + std::to_string(rw) + "U)", rw, false});
            return true;
        }
        case Opcode::XOR:
        case Opcode::XNOR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t rw = std::max(a.width, b.width);
            if (rw > 64) rw = 64;
            std::string e = "cas_4s_xor(" + a.expr + ", " + b.expr + ", " + std::to_string(rw) + "U)";
            if (inst.op == Opcode::XNOR) e = "cas_4s_not(" + e + ", " + std::to_string(rw) + "U)";
            stack.push_back({e, rw, false});
            return true;
        }
        case Opcode::EQ:
        case Opcode::NE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({std::string(inst.op == Opcode::EQ ? "cas_4s_eq(" : "cas_4s_ne(") + a.expr + ", " + b.expr + ")", 1, false});
            return true;
        }
        case Opcode::CASE_EQ:
        case Opcode::CASE_NE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            std::string op_s = (inst.op == Opcode::CASE_EQ) ? "==" : "!=";
            stack.push_back({"Cas4s{(((" + a.expr + ").a " + op_s + " (" + b.expr + ").a) && ((" + a.expr + ").b " + op_s + " (" + b.expr + ").b)) ? 1ULL : 0ULL, 0ULL}", 1, false});
            return true;
        }
        case Opcode::CASEZ_EQ: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"cas_4s_casez_eq(" + a.expr + ", " + b.expr + ", " + std::to_string(w) + "U)", 1, false});
            return true;
        }
        case Opcode::CASEX_EQ: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"cas_4s_casex_eq(" + a.expr + ", " + b.expr + ", " + std::to_string(w) + "U)", 1, false});
            return true;
        }
        case Opcode::LOGIC_AND: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_4s_logic_and(" + a.expr + ", " + b.expr + ")", 1, false});
            return true;
        }
        case Opcode::LOGIC_OR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_4s_logic_or(" + a.expr + ", " + b.expr + ")", 1, false});
            return true;
        }
        case Opcode::TERNARY_MUX: {
            if (stack.size() < 3) return false;
            auto f = stack.back(); stack.pop_back();
            auto t = stack.back(); stack.pop_back();
            auto c = stack.back(); stack.pop_back();
            uint32_t rw = std::max(t.width, f.width);
            if (rw > 64) rw = 64;
            stack.push_back({"cas_4s_mux(" + c.expr + ", " + t.expr + ", " + f.expr + ", " + std::to_string(rw) + "U)", rw, t.is_signed && f.is_signed});
            return true;
        }
        case Opcode::EXTRACT_SLICE: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            uint32_t sw = inst.arg0 ? inst.arg0 : 1;
            uint32_t lsb = inst.arg1;
            if (sw > 64) return false;
            stack.push_back({"cas_4s_slice(" + a.expr + ", " + std::to_string(lsb) + "U, " + std::to_string(sw) + "U)", sw, false});
            return true;
        }
        case Opcode::EXTRACT_DYN_SLICE: {
            if (stack.size() < 2) return false;
            auto idx = stack.back(); stack.pop_back();
            auto base = stack.back(); stack.pop_back();
            uint32_t sw = inst.arg0 ? inst.arg0 : 1;
            if (sw > 64) return false;
            stack.push_back({"cas_4s_dyn_slice(" + base.expr + ", " + std::to_string(base.width) + "U, " + idx.expr + ", " + std::to_string(idx.width) + "U, " + std::to_string(sw) + "U, " + std::to_string(inst.arg1) + "U, " + hex_u64(inst.imm64) + ")", sw, false});
            return true;
        }
        case Opcode::CONCAT: {
            uint32_t n = inst.arg0;
            uint32_t tot_w = inst.arg1;
            if (n == 0 || stack.size() < n || tot_w > 64) return false;
            std::vector<Stack4sItem> ops(n);
            for (int i = (int)n - 1; i >= 0; --i) {
                ops[i] = stack.back(); stack.pop_back();
            }
            std::string cur = "Cas4s{0ULL, 0ULL}";
            uint32_t cw = 0;
            for (int i = (int)n - 1; i >= 0; --i) {
                if (cw == 0) {
                    cur = "cas_4s_mask(" + ops[i].expr + ", " + std::to_string(ops[i].width) + "U)";
                } else {
                    cur = "cas_4s_concat(" + ops[i].expr + ", " + cur + ", " + std::to_string(cw) + "U, " + std::to_string(cw + ops[i].width) + "U)";
                }
                cw += ops[i].width;
            }
            stack.push_back({cur, tot_w ? tot_w : cw, false});
            return true;
        }
        case Opcode::REPLICATE: {
            if (stack.empty()) return false;
            auto u = stack.back(); stack.pop_back();
            uint32_t cnt = inst.arg0;
            uint32_t uw = u.width ? u.width : 1;
            if (uw * cnt > 64) return false;
            stack.push_back({"cas_4s_replicate(" + u.expr + ", " + std::to_string(uw) + "U, " + std::to_string(cnt) + "U)", uw * cnt, false});
            return true;
        }
        default:
            return false;
    }
}

bool decompile_4s_rca(const ResolvedContinuousAssign& rca, size_t id, size_t num_nets,
                      const std::vector<Net>* netlist, std::ostream& out) {
    if (!rca.compiled_expr.is_compiled || rca.compiled_expr.is_pure_2state_64) return false;
    if (rca.drivers.size() != 1 || rca.target.width > 64) return false;
    uint32_t target_id = rca.target.net_id;
    if (target_id >= num_nets) return false;
    uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : rca.target.width;
    if (net_w > 64) return false;

    std::vector<Stack4sItem> stack;
    for (const auto& inst : rca.compiled_expr.instructions) {
        if (!eval_4s_opcode(inst, stack, num_nets, netlist, "aval", "bval")) return false;
    }
    if (stack.size() != 1) return false;
    auto res = stack.back();
    uint32_t tw = rca.target.width;
    uint32_t off = rca.target.offset;

    out << "extern \"C\" void eval_native_4s_rca_" << id << "(uint64_t* __restrict aval, uint64_t* __restrict bval) {\n";
    out << "  Cas4s r = cas_4s_mask(" << res.expr << ", " << tw << "U);\n";
    if (off == 0 && tw == net_w) {
        out << "  aval[" << target_id << "] = r.a;\n";
        out << "  bval[" << target_id << "] = r.b;\n";
    } else {
        uint64_t sm = (tw >= 64) ? ~0ULL : (((1ULL << tw) - 1ULL) << off);
        uint64_t nm = (net_w >= 64) ? ~0ULL : ((1ULL << net_w) - 1ULL);
        out << "  aval[" << target_id << "] = ((aval[" << target_id << "] & ~" << hex_u64(sm) << ") | ((r.a << " << off << "U) & " << hex_u64(sm) << ")) & " << hex_u64(nm) << ";\n";
        out << "  bval[" << target_id << "] = ((bval[" << target_id << "] & ~" << hex_u64(sm) << ") | ((r.b << " << off << "U) & " << hex_u64(sm) << ")) & " << hex_u64(nm) << ";\n";
    }
    out << "}\n\n";
    return true;
}

bool decompile_4s_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                       const std::vector<Net>* netlist, std::ostream& out) {
    if (!bp.is_bytecode_compiled || bp.compiled_body.is_pure_2state_64) return false;
    if (!bp.compiled_body.mem_table.empty() || bp.compiled_body.num_locals > 0) return false;
    if (bp.comb_target_nets.empty() || bp.comb_target_nets.size() > 32) return false;
    for (uint32_t tid : bp.comb_target_nets) {
        if (tid >= num_nets || (netlist && tid < netlist->size() && (*netlist)[tid].width > 64)) return false;
    }

    const auto& insts = bp.compiled_body.instructions;
    std::vector<bool> is_jump_target(insts.size() + 1, false);
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        if (insts[pc].op == Opcode::JUMP || insts[pc].op == Opcode::JUMP_IF_ZERO) {
            int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(insts[pc].arg0);
            if (target < 0 || static_cast<size_t>(target) > insts.size()) return false;
            is_jump_target[target] = true;
        }
    }

    std::ostringstream body;
    std::vector<Stack4sItem> stack;
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        if (is_jump_target[pc]) {
            if (!stack.empty()) return false;
            body << "  L_" << pc << ":;\n";
        }
        const auto& inst = insts[pc];
        switch (inst.op) {
            case Opcode::JUMP: {
                if (!stack.empty()) return false;
                int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(inst.arg0);
                body << "  goto L_" << target << ";\n";
                break;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (stack.empty()) return false;
                auto cond = stack.back(); stack.pop_back();
                if (!stack.empty()) return false;
                int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(inst.arg0);
                body << "  { Cas4s _c = " << cond.expr << "; if ((_c.a & ~_c.b) == 0ULL) goto L_" << target << "; }\n";
                break;
            }
            case Opcode::STORE_NET_U64:
            case Opcode::STORE_NET_VAL: {
                if (stack.empty()) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t tid = inst.arg0;
                if (tid >= num_nets) return false;
                uint32_t tw = (netlist && tid < netlist->size()) ? (*netlist)[tid].width : inst.arg1;
                if (tw > 64) return false;
                body << "  { Cas4s _r = cas_4s_mask(" << val.expr << ", " << tw << "U); aval[" << tid << "] = _r.a; bval[" << tid << "] = _r.b; }\n";
                break;
            }
            case Opcode::STORE_NET_SLICE: {
                if (stack.empty()) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t tid = inst.arg0;
                uint32_t sw = inst.arg1;
                uint32_t lsb = static_cast<uint32_t>(inst.imm64);
                if (tid >= num_nets || sw > 64 || lsb >= 64) return false;
                uint32_t nw = (netlist && tid < netlist->size()) ? (*netlist)[tid].width : 64;
                if (nw > 64 || lsb + sw > 64) return false;
                uint64_t sm = ((sw >= 64 ? ~0ULL : ((1ULL << sw) - 1ULL)) << lsb);
                uint64_t nm = (nw >= 64) ? ~0ULL : ((1ULL << nw) - 1ULL);
                body << "  { Cas4s _r = cas_4s_mask(" << val.expr << ", " << sw << "U); "
                     << "aval[" << tid << "] = ((aval[" << tid << "] & ~" << hex_u64(sm) << ") | ((_r.a << " << lsb << "U) & " << hex_u64(sm) << ")) & " << hex_u64(nm) << "; "
                     << "bval[" << tid << "] = ((bval[" << tid << "] & ~" << hex_u64(sm) << ") | ((_r.b << " << lsb << "U) & " << hex_u64(sm) << ")) & " << hex_u64(nm) << "; }\n";
                break;
            }
            case Opcode::DONE:
                break;
            default: {
                if (!eval_4s_opcode(inst, stack, num_nets, netlist, "aval", "bval")) return false;
                break;
            }
        }
    }
    if (is_jump_target[insts.size()]) body << "  L_" << insts.size() << ":;\n";
    if (!stack.empty()) return false;

    out << "extern \"C\" void eval_native_4s_proc_" << id << "(uint64_t* __restrict aval, uint64_t* __restrict bval) {\n";
    out << body.str();
    out << "}\n\n";
    return true;
}

struct StackWideItem {
    std::string expr;
    uint32_t width;
};

static bool eval_wide_opcode(const BytecodeInst& inst, std::vector<StackWideItem>& stack,
                             size_t num_nets, const std::vector<Net>* netlist) {
    switch (inst.op) {
        case Opcode::PUSH_CONST_U64: {
            uint32_t w = inst.arg0 ? inst.arg0 : 1;
            if (w > 512) return false;
            stack.push_back({"cas_wide_from_u64(" + hex_u64(inst.imm64) + ", 0ULL, " + std::to_string(w) + "U)", w});
            return true;
        }
        case Opcode::PUSH_CONST_VAL: {
            uint32_t w = inst.arg0 ? inst.arg0 : (inst.imm_val.width ? inst.imm_val.width : 1);
            if (w > 512 || inst.imm_val.is_real || inst.imm_val.is_string) return false;
            if (w <= 64) {
                stack.push_back({"cas_wide_from_u64(" + hex_u64(inst.imm_val.aval) + ", " + hex_u64(inst.imm_val.bval) + ", " + std::to_string(w) + "U)", w});
                return true;
            }
            size_t nw = (w + 63) / 64;
            std::ostringstream oss;
            oss << "CasWide{{";
            for (size_t i = 0; i < 8; ++i) {
                if (i) oss << ",";
                oss << hex_u64((i < nw && i < inst.imm_val.wide_aval.size()) ? inst.imm_val.wide_aval[i] : 0ULL);
            }
            oss << "},{";
            for (size_t i = 0; i < 8; ++i) {
                if (i) oss << ",";
                oss << hex_u64((i < nw && i < inst.imm_val.wide_bval.size()) ? inst.imm_val.wide_bval[i] : 0ULL);
            }
            oss << "}}";
            stack.push_back({oss.str(), w});
            return true;
        }
        case Opcode::PUSH_NET_U64:
        case Opcode::PUSH_NET_VAL: {
            uint32_t nid = inst.arg0;
            if (nid >= num_nets) return false;
            uint32_t w = (netlist && nid < netlist->size()) ? (*netlist)[nid].width : inst.arg1;
            if (w == 0 || w > 512) return false;
            if (netlist && nid < netlist->size() && ((*netlist)[nid].type_name == "real" || (*netlist)[nid].type_name == "shortreal" || (*netlist)[nid].type_name == "string")) return false;
            stack.push_back({"cas_wide_load(nets_a, nets_b, wide_a, wide_b, " + std::to_string(nid) + "U, " + std::to_string(w) + "U)", w});
            return true;
        }
        case Opcode::EXTRACT_SLICE: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            uint32_t sw = inst.arg0 ? inst.arg0 : 1;
            uint32_t lsb = inst.arg1;
            if (sw > 512) return false;
            stack.push_back({"cas_wide_slice(" + a.expr + ", " + std::to_string(lsb) + "U, " + std::to_string(sw) + "U)", sw});
            return true;
        }
        case Opcode::CONCAT: {
            uint32_t n = inst.arg0;
            uint32_t tot_w = inst.arg1;
            if (n == 0 || stack.size() < n || tot_w > 512) return false;
            std::vector<StackWideItem> ops(n);
            for (int i = (int)n - 1; i >= 0; --i) {
                ops[i] = stack.back(); stack.pop_back();
            }
            std::string cur = "CasWide{}";
            uint32_t cw = 0;
            for (int i = (int)n - 1; i >= 0; --i) {
                if (cw + ops[i].width > 512) return false;
                if (cw == 0) {
                    cur = "cas_wide_mask(" + ops[i].expr + ", " + std::to_string(ops[i].width) + "U)";
                } else {
                    cur = "cas_wide_concat(" + ops[i].expr + ", " + cur + ", " + std::to_string(cw) + "U, " + std::to_string(cw + ops[i].width) + "U)";
                }
                cw += ops[i].width;
            }
            stack.push_back({cur, tot_w ? tot_w : cw});
            return true;
        }
        case Opcode::REPLICATE: {
            if (stack.empty()) return false;
            auto u = stack.back(); stack.pop_back();
            uint32_t cnt = inst.arg0;
            uint32_t uw = u.width ? u.width : 1;
            if (uw * cnt > 512) return false;
            stack.push_back({"cas_wide_replicate(" + u.expr + ", " + std::to_string(uw) + "U, " + std::to_string(cnt) + "U)", uw * cnt});
            return true;
        }
        case Opcode::BIT_NOT: {
            if (stack.empty()) return false;
            auto a = stack.back(); stack.pop_back();
            stack.push_back({"cas_wide_not(" + a.expr + ", " + std::to_string(a.width) + "U)", a.width});
            return true;
        }
        case Opcode::AND:
        case Opcode::OR:
        case Opcode::XOR: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t rw = std::min(512U, std::max(a.width, b.width));
            int op_code = (inst.op == Opcode::AND) ? 0 : (inst.op == Opcode::OR ? 1 : 2);
            stack.push_back({"cas_wide_bitop(" + a.expr + ", " + b.expr + ", " + std::to_string(rw) + "U, " + std::to_string(op_code) + ")", rw});
            return true;
        }
        case Opcode::EQ:
        case Opcode::NE: {
            if (stack.size() < 2) return false;
            auto b = stack.back(); stack.pop_back();
            auto a = stack.back(); stack.pop_back();
            uint32_t w = std::max(a.width, b.width);
            stack.push_back({"cas_wide_eq(" + a.expr + ", " + b.expr + ", " + std::to_string(w) + "U, " + (inst.op == Opcode::NE ? "true" : "false") + ")", 1});
            return true;
        }
        case Opcode::TERNARY_MUX: {
            if (stack.size() < 3) return false;
            auto f = stack.back(); stack.pop_back();
            auto t = stack.back(); stack.pop_back();
            auto c = stack.back(); stack.pop_back();
            uint32_t rw = std::min(512U, std::max(t.width, f.width));
            stack.push_back({"cas_wide_mux(" + c.expr + ", " + t.expr + ", " + f.expr + ", " + std::to_string(rw) + "U)", rw});
            return true;
        }
        default:
            return false;
    }
}

bool decompile_wide_rca(const ResolvedContinuousAssign& rca, size_t id, size_t num_nets,
                        const std::vector<Net>* netlist, std::ostream& out) {
    if (!rca.compiled_expr.is_compiled || rca.drivers.size() != 1) return false;
    uint32_t target_id = rca.target.net_id;
    if (target_id >= num_nets) return false;
    uint32_t net_w = (netlist && target_id < netlist->size()) ? (*netlist)[target_id].width : rca.target.width;
    if (net_w <= 64 || net_w > 512) return false;
    if (rca.target.offset != 0 || rca.target.width != net_w) return false;

    std::vector<StackWideItem> stack;
    for (const auto& inst : rca.compiled_expr.instructions) {
        if (!eval_wide_opcode(inst, stack, num_nets, netlist)) return false;
    }
    if (stack.size() != 1) return false;

    out << "extern \"C\" void eval_native_wide_rca_" << id
        << "(const uint64_t* __restrict nets_a, const uint64_t* __restrict nets_b, uint64_t* __restrict wide_a, uint64_t* __restrict wide_b) {\n";
    out << "  CasWide r = " << stack.back().expr << ";\n";
    out << "  cas_wide_store(nullptr, nullptr, wide_a, wide_b, " << target_id << "U, " << net_w << "U, r);\n";
    out << "}\n\n";
    return true;
}

bool decompile_wide_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                         const std::vector<Net>* netlist, std::ostream& out) {
    if (!bp.is_bytecode_compiled || !bp.compiled_body.mem_table.empty() || bp.compiled_body.num_locals > 0) return false;
    if (bp.comb_target_nets.empty() || bp.comb_target_nets.size() > 32) return false;
    bool has_wide_target = false;
    for (uint32_t tid : bp.comb_target_nets) {
        if (tid >= num_nets) return false;
        uint32_t tw = (netlist && tid < netlist->size()) ? (*netlist)[tid].width : 0;
        if (tw > 512) return false;
        if (tw > 64) has_wide_target = true;
    }
    if (!has_wide_target) return false;

    const auto& insts = bp.compiled_body.instructions;
    std::vector<bool> is_jump_target(insts.size() + 1, false);
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        if (insts[pc].op == Opcode::JUMP || insts[pc].op == Opcode::JUMP_IF_ZERO) {
            int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(insts[pc].arg0);
            if (target < 0 || static_cast<size_t>(target) > insts.size()) return false;
            is_jump_target[target] = true;
        }
    }

    std::ostringstream body;
    std::vector<StackWideItem> stack;
    for (size_t pc = 0; pc < insts.size(); ++pc) {
        if (is_jump_target[pc]) {
            if (!stack.empty()) return false;
            body << "  L_" << pc << ":;\n";
        }
        const auto& inst = insts[pc];
        switch (inst.op) {
            case Opcode::JUMP: {
                if (!stack.empty()) return false;
                int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(inst.arg0);
                body << "  goto L_" << target << ";\n";
                break;
            }
            case Opcode::JUMP_IF_ZERO: {
                if (stack.empty()) return false;
                auto cond = stack.back(); stack.pop_back();
                if (!stack.empty()) return false;
                int32_t target = static_cast<int32_t>(pc) + static_cast<int32_t>(inst.arg0);
                body << "  { CasWide _c = " << cond.expr << "; if ((_c.a[0] & ~_c.b[0]) == 0ULL) goto L_" << target << "; }\n";
                break;
            }
            case Opcode::STORE_NET_U64:
            case Opcode::STORE_NET_VAL: {
                if (stack.empty()) return false;
                auto val = stack.back(); stack.pop_back();
                uint32_t tid = inst.arg0;
                if (tid >= num_nets) return false;
                uint32_t tw = (netlist && tid < netlist->size()) ? (*netlist)[tid].width : inst.arg1;
                if (tw == 0 || tw > 512) return false;
                body << "  cas_wide_store(const_cast<uint64_t*>(nets_a), const_cast<uint64_t*>(nets_b), wide_a, wide_b, " << tid << "U, " << tw << "U, " << val.expr << ");\n";
                break;
            }
            case Opcode::DONE:
                break;
            default: {
                if (!eval_wide_opcode(inst, stack, num_nets, netlist)) return false;
                break;
            }
        }
    }
    if (is_jump_target[insts.size()]) body << "  L_" << insts.size() << ":;\n";
    if (!stack.empty()) return false;

    out << "extern \"C\" void eval_native_wide_proc_" << id
        << "(const uint64_t* __restrict nets_a, const uint64_t* __restrict nets_b, uint64_t* __restrict wide_a, uint64_t* __restrict wide_b) {\n";
    out << body.str();
    out << "}\n\n";
    return true;
}

} // namespace cas_codegen_ext
