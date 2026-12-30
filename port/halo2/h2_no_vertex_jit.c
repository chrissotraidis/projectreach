/*
 * port/halo2/h2_no_vertex_jit.c: Apple zero-JIT, bit-exact cached-plan NEON
 * replacement for upstream port/graphics/graphics_program_code.c.
 *
 * Guarantees:
 *   1. ZERO runtime code generation, ZERO W->X transitions, ZERO PROT_EXEC
 *      pages — 100% AOT-compiled ARM64 NEON C code compatible with iOS, iPadOS,
 *      and Mac Catalyst (H9).
 *   2. 100% bit-for-bit identical output to upstream port_rows_loops:
 *      - Compiled with -ffp-contract=off (no FMA rounding differences).
 *      - Speculatively runs all vector mul/add/mad/dot ops using raw NEON
 *        vmulq_f32 / vmulq_laneq_f32 / vaddq_f32 with zero per-op FP->GPR
 *        stalls, accumulating `nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r))`.
 *      - Checking `vminvq_u32(nan_ok) == 0` ONCE at the end of the entire
 *        block catches every IEEE-754 NaN edge case (0*Inf, 0*NaN, NaN+x) and
 *        returns 0 so graphics_program_rows.c transparently reruns that block
 *        through exact port_rows_begin + port_rows_loops.
 *      - Caches compiled data-only plans by shader words (eliminating repeated
 *        port_program_plan_rows() rebuilds on shader switches), keeps constants
 *        in NEON registers (no PORT_ROW_CONSTANT stores/reloads), and runs
 *        register-resident per-group loops (no stack vector[4] buffer or
 *        memmove copies).
 *      - Supports HALO2_PORT_VERTEX_CODE=check (bit-exact comparison against
 *        port_rows_loops on every vertex block) and HALO2_PORT_VERTEX_CODE=0.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "graphics_program_internal.h"

static int h2_vcode_override = -1;
static unsigned long h2_vcode_runs = 0;
static unsigned long h2_vcode_plans = 0;
static unsigned long h2_vcode_again = 0;
static unsigned long h2_vcode_checked = 0;
static unsigned long h2_vcode_differ = 0;

/* ---- Specialized data-only plan opcodes (100% AOT, zero JIT) ---- */

enum h2_fast_op {
    H2_OP_GENERIC = 0,
    /* Unswizzled const-B dot products writing 1 or 2 rows directly (no sign on A) */
    H2_OP_DOT4_CONST_B,
    H2_OP_DOT3_CONST_B,
    H2_OP_DPH_CONST_B,
    /* General single-issue dot products (optional inline constant & signs) */
    H2_OP_DOT4,
    H2_OP_DOT3,
    H2_OP_DPH,
    /* Fast register-resident elementwise vector ops (no neg, inline const, no stack spill) */
    H2_OP_MAD_FAST,
    H2_OP_MUL_FAST,
    H2_OP_ADD_FAST,
    H2_OP_MOV_FAST,
    /* Signed elementwise vector ops (inline const, no stack spill) */
    H2_OP_MAD_SIGN,
    H2_OP_MUL_SIGN,
    H2_OP_ADD_SIGN,
    H2_OP_MOV_SIGN,
    /* Comparisons / min / max (inline const, no stack spill) */
    H2_OP_COMPARE,
    /* Pure scalar fast ops (OVER, OVER_HELD, OVER_ROOT, MOVE) */
    H2_OP_SCALAR_FAST,
};

struct h2_fast_step {
    uint16_t a[4], b[4], c[4]; /* byte offset into rows (or swiz 0..3 when const bit set) */
    int32_t const_index;
    uint8_t op;
    uint8_t vop, sop;
    uint8_t vmask, smask, omask;
    uint8_t vparts, sparts;
    uint8_t vrow, srow, orow;
    uint8_t dst_row0, dst_row1; /* direct single-row targets (0xFF = none) */
    uint8_t neg_mask;           /* bit 0: A, bit 1: B, bit 2: C */
    uint8_t const_which;        /* bit 0: A, bit 1: B, bit 2: C, bit 4: indexed */
    uint8_t out_from_scalar;
    uint8_t position, position_back;
    uint8_t constant_mode;      /* 0 none, 1 static, 2 indexed */
};

#define H2_PLAN_CACHE_SLOTS 128

struct h2_cached_plan {
    int valid;
    uint64_t hash;
    DWORD steps;
    DWORD words[PORT_PROGRAM_SLOTS][4];
    struct port_row_shape shape;
    uint8_t needs_zero;
    uint8_t needs_addr;
    struct h2_fast_step plan[PORT_PROGRAM_SLOTS];
};

static struct h2_cached_plan h2_plan_cache[H2_PLAN_CACHE_SLOTS];
static struct h2_cached_plan const *h2_cur_plan = NULL;

int port_row_code_mode(void)
{
    if (h2_vcode_override >= 0)
        return h2_vcode_override;
    const char *env = getenv("HALO2_PORT_VERTEX_CODE");
    if (!env || !env[0])
        return 1;
    if (strcmp(env, "0") == 0)
        return 0;
    if (strcmp(env, "check") == 0)
        return 2;
    return 1;
}

int port_program_code_choose(int mode)
{
    int prev = port_row_code_mode();
    h2_vcode_override = mode;
    port_program_rows_forget();
    return prev;
}

void port_program_code_counts(unsigned long counts[6])
{
    counts[0] = h2_vcode_runs;
    counts[1] = h2_vcode_plans;
    counts[2] = 0;
    counts[3] = 0;
    counts[4] = h2_vcode_checked;
    counts[5] = h2_vcode_differ;
}

unsigned long port_program_code_again_count(void)
{
    return h2_vcode_again;
}

void port_row_code_compared(int different)
{
    h2_vcode_checked++;
    if (different) {
        h2_vcode_differ++;
        if (h2_vcode_differ <= 5) {
            fprintf(stderr, "[HaloPad-H2] VERTEX_CODE_CHECK MISMATCH #%lu (checked=%lu)\n",
                    h2_vcode_differ, h2_vcode_checked);
        }
    } else if (h2_vcode_checked == 1000 || (h2_vcode_checked % 100000) == 0) {
        fprintf(stderr, "[HaloPad-H2] VERTEX_CODE_CHECK verified=%lu mismatches=%lu fallbacks=%lu\n",
                h2_vcode_checked, h2_vcode_differ, h2_vcode_again);
    }
}

/* ---- Plan compiler (pure data transform, zero machine code) ---- */

static uint64_t h2_hash_program(DWORD const (*words)[4], DWORD steps)
{
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)steps;
    for (DWORD i = 0; i < steps; i++) {
        uint64_t lo = (uint64_t)words[i][0] | ((uint64_t)words[i][1] << 32);
        uint64_t hi = (uint64_t)words[i][2] | ((uint64_t)words[i][3] << 32);
        h = (h ^ lo) * 1099511628211ULL;
        h = (h ^ hi) * 1099511628211ULL;
    }
    return h;
}

static int h2_single_mask_comp(uint8_t mask)
{
    switch (mask) {
    case 8: return 0;
    case 4: return 1;
    case 2: return 2;
    case 1: return 3;
    default: return -1;
    }
}

static int h2_sign_is_neg(__m128 s)
{
    uint32_t bits;
    memcpy(&bits, &s, sizeof(bits));
    return bits != 0;
}

static int h2_is_const_place(uint16_t place)
{
    return place >= (uint16_t)PORT_ROW_PLACE(PORT_ROW_CONSTANT) &&
           place < (uint16_t)PORT_ROW_PLACE(PORT_ROW_ZERO);
}

static int h2_is_zero_place(uint16_t place)
{
    return place >= (uint16_t)PORT_ROW_PLACE(PORT_ROW_ZERO) &&
           place < (uint16_t)PORT_ROW_PLACE(PORT_ROW_ADDRESS);
}

static void h2_compile_plan(struct h2_cached_plan *dst, DWORD const (*words)[4], DWORD steps, uint64_t hash)
{
    port_program_plan_rows();
    dst->valid = 1;
    dst->hash = hash;
    dst->steps = steps;
    memcpy(dst->words, words, (size_t)steps * 4 * sizeof(DWORD));
    dst->shape = port_row_shape;
    dst->needs_zero = 0;
    dst->needs_addr = 0;

    for (DWORD n = 0; n < steps; n++) {
        struct port_row_step const *s = &port_row_steps[n];
        struct h2_fast_step *f = &dst->plan[n];
        memset(f, 0, sizeof(*f));
        for (int i = 0; i < 4; i++) {
            f->a[i] = s->a[i];
            f->b[i] = s->b[i];
            f->c[i] = s->c[i];
            if (h2_is_zero_place(s->a[i]) || h2_is_zero_place(s->b[i]) || h2_is_zero_place(s->c[i]))
                dst->needs_zero = 1;
        }
        f->const_index = (int32_t)s->constant_index;
        f->vop = s->vector_op;
        f->sop = s->scalar_op;
        f->vmask = s->vector_mask;
        f->smask = s->scalar_mask;
        f->omask = s->output_mask;
        f->vparts = s->vector_parts;
        f->sparts = s->scalar_parts;
        f->vrow = s->vector_row;
        f->srow = s->scalar_row;
        f->orow = s->output_row;
        f->dst_row0 = 0xFF;
        f->dst_row1 = 0xFF;
        f->out_from_scalar = s->output_from_scalar;
        f->position = s->position;
        f->position_back = s->position_back;
        f->constant_mode = s->constant;
        if (s->constant == 2)
            dst->needs_addr = 1;
        if (h2_sign_is_neg(s->sign[0])) f->neg_mask |= 1;
        if (h2_sign_is_neg(s->sign[1])) f->neg_mask |= 2;
        if (h2_sign_is_neg(s->sign[2])) f->neg_mask |= 4;

        uint8_t cw = 0;
        if (s->constant == 1) {
            if (h2_is_const_place(s->a[0])) cw |= 1;
            if (h2_is_const_place(s->b[0])) cw |= 2;
            if (h2_is_const_place(s->c[0])) cw |= 4;
        } else if (s->constant == 2) {
            cw = 16;
        }
        f->const_which = cw;

        /* Classify fast single-issue steps */
        if (!s->position && !s->position_back && s->constant != 2) {
            if (s->vector_op != PORT_VECTOR_NONE && s->scalar_parts == 0 && s->vector_parts != 0) {
                /* Convert static-constant operand places into 0..3 lane swizzles for register-resident fast paths */
                int is_dot = (s->vector_op == PORT_VECTOR_DOT4 ||
                              s->vector_op == PORT_VECTOR_DOT3 ||
                              s->vector_op == PORT_VECTOR_DOT_POINT);
                if (is_dot) {
                    int vc = s->vector_mask ? h2_single_mask_comp(s->vector_mask) : -2;
                    int oc = s->output_mask ? h2_single_mask_comp(s->output_mask) : -2;
                    int b_unswizzled = (cw == 2) &&
                        s->b[0] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 0) &&
                        s->b[1] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 1) &&
                        s->b[2] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 2) &&
                        (s->vector_op == PORT_VECTOR_DOT3 || s->b[3] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 3));
                    if (b_unswizzled && !(f->neg_mask & 1) && vc != -1 && oc != -1 && (vc >= 0 || oc >= 0)) {
                        if (vc >= 0) {
                            f->dst_row0 = (uint8_t)(s->vector_row + vc);
                            if (oc >= 0) f->dst_row1 = (uint8_t)(s->output_row + oc);
                        } else {
                            f->dst_row0 = (uint8_t)(s->output_row + oc);
                        }
                        f->op = (s->vector_op == PORT_VECTOR_DOT4) ? H2_OP_DOT4_CONST_B :
                                (s->vector_op == PORT_VECTOR_DOT3) ? H2_OP_DOT3_CONST_B :
                                                                     H2_OP_DPH_CONST_B;
                        continue;
                    }
                    f->op = (s->vector_op == PORT_VECTOR_DOT4) ? H2_OP_DOT4 :
                            (s->vector_op == PORT_VECTOR_DOT3) ? H2_OP_DOT3 :
                                                                 H2_OP_DPH;
                    if (cw & 1) for (int i = 0; i < 4; i++) f->a[i] = (uint16_t)((s->a[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                    if (cw & 2) for (int i = 0; i < 4; i++) f->b[i] = (uint16_t)((s->b[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                    continue;
                }
                if (s->vector_op == PORT_VECTOR_MULTIPLY_ADD ||
                    s->vector_op == PORT_VECTOR_MULTIPLY ||
                    s->vector_op == PORT_VECTOR_ADD ||
                    s->vector_op == PORT_VECTOR_MOVE ||
                    s->vector_op == PORT_VECTOR_LEAST ||
                    s->vector_op == PORT_VECTOR_MOST ||
                    s->vector_op == PORT_VECTOR_BELOW ||
                    s->vector_op == PORT_VECTOR_NOT_BELOW) {
                    if (cw & 1) for (int i = 0; i < 4; i++) f->a[i] = (uint16_t)((s->a[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                    if (cw & 2) for (int i = 0; i < 4; i++) f->b[i] = (uint16_t)((s->b[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                    if (cw & 4) for (int i = 0; i < 4; i++) f->c[i] = (uint16_t)((s->c[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                    if (s->vector_op == PORT_VECTOR_MULTIPLY_ADD)
                        f->op = f->neg_mask ? H2_OP_MAD_SIGN : H2_OP_MAD_FAST;
                    else if (s->vector_op == PORT_VECTOR_MULTIPLY)
                        f->op = (f->neg_mask & 3) ? H2_OP_MUL_SIGN : H2_OP_MUL_FAST;
                    else if (s->vector_op == PORT_VECTOR_ADD)
                        f->op = (f->neg_mask & 5) ? H2_OP_ADD_SIGN : H2_OP_ADD_FAST;
                    else if (s->vector_op == PORT_VECTOR_MOVE)
                        f->op = (f->neg_mask & 1) ? H2_OP_MOV_SIGN : H2_OP_MOV_FAST;
                    else
                        f->op = H2_OP_COMPARE;
                    continue;
                }
            } else if (s->vector_op == PORT_VECTOR_NONE && s->scalar_parts != 0 &&
                       s->scalar_op >= PORT_SCALAR_MOVE && s->scalar_op <= PORT_SCALAR_OVER_ROOT) {
                if (cw & 4) for (int i = 0; i < 4; i++) f->c[i] = (uint16_t)((s->c[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                f->op = H2_OP_SCALAR_FAST;
                continue;
            }
        }
        f->op = H2_OP_GENERIC;
    }
    h2_vcode_plans++;
}

int port_row_code_find(void)
{
    DWORD const steps = port_program_blocks.steps;
    DWORD const (*words)[4] = &port_program_memory[port_program_blocks.start];
    uint64_t const hash = h2_hash_program(words, steps);
    unsigned const slot = (unsigned)(hash & (H2_PLAN_CACHE_SLOTS - 1));
    struct h2_cached_plan *entry = &h2_plan_cache[slot];

    if (entry->valid && entry->hash == hash && entry->steps == steps &&
        memcmp(entry->words, words, (size_t)steps * 4 * sizeof(DWORD)) == 0) {
        port_row_shape = entry->shape;
        h2_cur_plan = entry;
        return 1;
    }

    /* Try neighbor slot (2-way associativity) before evicting */
    unsigned const alt_slot = (slot ^ 1u);
    struct h2_cached_plan *alt = &h2_plan_cache[alt_slot];
    if (alt->valid && alt->hash == hash && alt->steps == steps &&
        memcmp(alt->words, words, (size_t)steps * 4 * sizeof(DWORD)) == 0) {
        port_row_shape = alt->shape;
        h2_cur_plan = alt;
        return 1;
    }

    struct h2_cached_plan *target = !entry->valid ? entry : (!alt->valid ? alt : entry);
    h2_compile_plan(target, words, steps, hash);
    h2_cur_plan = target;
    return 1;
}

/* ---- Pure-NEON, zero-stall, zero-spill row evaluator ---- */

#define H2_INLINE static inline __attribute__((always_inline))
#define H2_RPTR(place) ((float32x4_t const *)((char const *)rows + (place)))
#define H2_ROW_AT(place) (*(float32x4_t const *)((char const *)rows + (place) + (int)sizeof(__m128) * g))
#define H2_XOR(v, s) vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), (s)))
#define H2_PARTS(mask) for (int i = 0; i < 4; i++) if ((mask) & (8u >> i))

H2_INLINE float32x4_t h2_neg4(float32x4_t v)
{
    uint32x4_t const sign = vdupq_n_u32(0x80000000u);
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), sign));
}

H2_INLINE float32x4_t h2_const_splat(float const *cp, uint16_t swiz, int neg)
{
    float32x4_t v = vdupq_n_f32(cp[swiz]);
    return neg ? h2_neg4(v) : v;
}

H2_INLINE void h2_rows_from_lanes(port_row *rows, int g,
                                  float const *l0, float const *l1,
                                  float const *l2, float const *l3)
{
    float32x4_t x = vld1q_f32(l0);
    float32x4_t y = vld1q_f32(l1);
    float32x4_t z = vld1q_f32(l2);
    float32x4_t w = vld1q_f32(l3);
    float32x4x2_t xy = vzipq_f32(x, y);
    float32x4x2_t zw = vzipq_f32(z, w);
    float32x4_t r0 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
    float32x4_t r1 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
    float32x4_t r2 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
    float32x4_t r3 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
    rows[0][g] = (__m128)r0;
    rows[1][g] = (__m128)r1;
    rows[2][g] = (__m128)r2;
    rows[3][g] = (__m128)r3;
}

H2_INLINE float32x4_t h2_row_rcc(float32x4_t x)
{
    float32x4_t const one = vdupq_n_f32(1.0f);
    float32x4_t const least = vdupq_n_f32(5.42101e-20f);
    float32x4_t const most = vdupq_n_f32(1.884467e19f);
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);
    float32x4_t const r = vdivq_f32(one, x);
    float32x4_t size = vabsq_f32(r);
    uint32x4_t below = vcltq_f32(size, least);
    size = vbslq_f32(below, least, size);
    uint32x4_t above = vcgtq_f32(size, most);
    size = vbslq_f32(above, most, size);
    uint32x4_t neg = vcltzq_f32(r);
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(size), vandq_u32(neg, sign_bit)));
}

H2_INLINE void h2_rows_init(port_row * __restrict rows, int groups, struct h2_cached_plan const * __restrict plan)
{
    float32x4_t const zero = vdupq_n_f32(0.0f);
    float32x4_t const one = vdupq_n_f32(1.0f);
    if (__builtin_expect(plan->needs_addr, 0)) {
        for (int g = 0; g < groups; g++)
            rows[PORT_ROW_ADDRESS][g] = (__m128)zero;
    }
    if (__builtin_expect(plan->needs_zero, 0)) {
        for (int g = 0; g < groups; g++) {
            rows[PORT_ROW_ZERO + 0][g] = (__m128)zero;
            rows[PORT_ROW_ZERO + 1][g] = (__m128)zero;
            rows[PORT_ROW_ZERO + 2][g] = (__m128)zero;
            rows[PORT_ROW_ZERO + 3][g] = (__m128)zero;
        }
    }
    int const zc = plan->shape.zero_count;
    for (int i = 0; i < zc; i++) {
        unsigned char const r = plan->shape.zeros[i];
        for (int g = 0; g < groups; g++)
            rows[r][g] = (__m128)zero;
    }
    int const oc = plan->shape.one_count;
    for (int i = 0; i < oc; i++) {
        unsigned char const r = plan->shape.ones[i];
        for (int g = 0; g < groups; g++)
            rows[r][g] = (__m128)one;
    }
}

H2_INLINE void h2_store_vec_g(port_row * __restrict rows, int g,
                              struct h2_fast_step const * __restrict s,
                              float32x4_t r0, float32x4_t r1, float32x4_t r2, float32x4_t r3)
{
    uint8_t const vm = s->vmask;
    if (vm) {
        port_row *vd = rows + s->vrow;
        if (vm & 8) vd[0][g] = (__m128)r0;
        if (vm & 4) vd[1][g] = (__m128)r1;
        if (vm & 2) vd[2][g] = (__m128)r2;
        if (vm & 1) vd[3][g] = (__m128)r3;
    }
    uint8_t const om = s->omask;
    if (om) {
        port_row *od = rows + s->orow;
        if (om & 8) od[0][g] = (__m128)r0;
        if (om & 4) od[1][g] = (__m128)r1;
        if (om & 2) od[2][g] = (__m128)r2;
        if (om & 1) od[3][g] = (__m128)r3;
    }
}

H2_INLINE int h2_rows_run_fast(port_row * __restrict rows, int const groups)
{
    struct h2_cached_plan const * __restrict plan = h2_cur_plan;
    h2_rows_init(rows, groups, plan);

    DWORD const steps = plan->steps;
    uint32x4_t nan_ok = vdupq_n_u32(0xFFFFFFFFu);
    float32x4_t const one = vdupq_n_f32(1.0f);
    float32x4_t const zero = vdupq_n_f32(0.0f);
    uint32x4_t const one_bits = vreinterpretq_u32_f32(one);
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);

    for (DWORD n = 0; n < steps; n++) {
        struct h2_fast_step const * __restrict s = &plan->plan[n];

        switch (s->op) {
        /* ---- Hottest path: unswizzled const-B dot products, direct 1-or-2 row store ---- */
        case H2_OP_DOT4_CONST_B: {
            float32x4_t cv = vld1q_f32(port_program_constant(s->const_index));
            if (s->neg_mask & 2) cv = h2_neg4(cv);
            float32x4_t const *a0 = H2_RPTR(s->a[0]);
            float32x4_t const *a1 = H2_RPTR(s->a[1]);
            float32x4_t const *a2 = H2_RPTR(s->a[2]);
            float32x4_t const *a3 = H2_RPTR(s->a[3]);
            float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0];
            float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL;
            for (int g = 0; g < groups; g++) {
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0);
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1);
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2);
                float32x4_t p3 = vmulq_laneq_f32(a3[g], cv, 3);
                float32x4_t sum = vaddq_f32(p3, vaddq_f32(p2, vaddq_f32(p0, p1)));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                d0[g] = sum;
                if (d1) d1[g] = sum;
            }
            continue;
        }
        case H2_OP_DOT3_CONST_B: {
            float32x4_t cv = vld1q_f32(port_program_constant(s->const_index));
            if (s->neg_mask & 2) cv = h2_neg4(cv);
            float32x4_t const *a0 = H2_RPTR(s->a[0]);
            float32x4_t const *a1 = H2_RPTR(s->a[1]);
            float32x4_t const *a2 = H2_RPTR(s->a[2]);
            float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0];
            float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL;
            for (int g = 0; g < groups; g++) {
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0);
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1);
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2);
                float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                d0[g] = sum;
                if (d1) d1[g] = sum;
            }
            continue;
        }
        case H2_OP_DPH_CONST_B: {
            float32x4_t cv = vld1q_f32(port_program_constant(s->const_index));
            if (s->neg_mask & 2) cv = h2_neg4(cv);
            float32x4_t const cw3 = vdupq_laneq_f32(cv, 3);
            float32x4_t const *a0 = H2_RPTR(s->a[0]);
            float32x4_t const *a1 = H2_RPTR(s->a[1]);
            float32x4_t const *a2 = H2_RPTR(s->a[2]);
            float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0];
            float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL;
            for (int g = 0; g < groups; g++) {
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0);
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1);
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2);
                float32x4_t sum = vaddq_f32(vaddq_f32(p2, vaddq_f32(p0, p1)), cw3);
                nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                d0[g] = sum;
                if (d1) d1[g] = sum;
            }
            continue;
        }

        /* ---- General single-issue dot products (zero stack spill, inline const) ---- */
        case H2_OP_DOT4:
        case H2_OP_DOT3:
        case H2_OP_DPH: {
            float const *cp = (s->const_which & 3) ? port_program_constant(s->const_index) : NULL;
            uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
            float32x4_t ca0, ca1, ca2, ca3, cb0, cb1, cb2, cb3;
            if (s->const_which & 1) {
                ca0 = h2_const_splat(cp, s->a[0], s->neg_mask & 1);
                ca1 = h2_const_splat(cp, s->a[1], s->neg_mask & 1);
                ca2 = h2_const_splat(cp, s->a[2], s->neg_mask & 1);
                ca3 = h2_const_splat(cp, s->a[3], s->neg_mask & 1);
            }
            if (s->const_which & 2) {
                cb0 = h2_const_splat(cp, s->b[0], s->neg_mask & 2);
                cb1 = h2_const_splat(cp, s->b[1], s->neg_mask & 2);
                cb2 = h2_const_splat(cp, s->b[2], s->neg_mask & 2);
                cb3 = h2_const_splat(cp, s->b[3], s->neg_mask & 2);
            }
            for (int g = 0; g < groups; g++) {
                float32x4_t a0 = (s->const_which & 1) ? ca0 : H2_XOR(H2_ROW_AT(s->a[0]), sa);
                float32x4_t a1 = (s->const_which & 1) ? ca1 : H2_XOR(H2_ROW_AT(s->a[1]), sa);
                float32x4_t a2 = (s->const_which & 1) ? ca2 : H2_XOR(H2_ROW_AT(s->a[2]), sa);
                float32x4_t b0 = (s->const_which & 2) ? cb0 : H2_XOR(H2_ROW_AT(s->b[0]), sb);
                float32x4_t b1 = (s->const_which & 2) ? cb1 : H2_XOR(H2_ROW_AT(s->b[1]), sb);
                float32x4_t b2 = (s->const_which & 2) ? cb2 : H2_XOR(H2_ROW_AT(s->b[2]), sb);
                float32x4_t sum = vaddq_f32(vmulq_f32(a2, b2), vaddq_f32(vmulq_f32(a0, b0), vmulq_f32(a1, b1)));
                if (s->op == H2_OP_DOT4) {
                    float32x4_t a3 = (s->const_which & 1) ? ca3 : H2_XOR(H2_ROW_AT(s->a[3]), sa);
                    float32x4_t b3 = (s->const_which & 2) ? cb3 : H2_XOR(H2_ROW_AT(s->b[3]), sb);
                    sum = vaddq_f32(vmulq_f32(a3, b3), sum);
                } else if (s->op == H2_OP_DPH) {
                    float32x4_t b3 = (s->const_which & 2) ? cb3 : H2_XOR(H2_ROW_AT(s->b[3]), sb);
                    sum = vaddq_f32(sum, b3);
                }
                nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                h2_store_vec_g(rows, g, s, sum, sum, sum, sum);
            }
            continue;
        }

        /* ---- Register-resident MAD (no neg, inline const, zero stack buffer) ---- */
        case H2_OP_MAD_FAST: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            float const *cp = cw ? port_program_constant(s->const_index) : NULL;
            float32x4_t ca0, ca1, ca2, ca3, cb0, cb1, cb2, cb3, cc0, cc1, cc2, cc3;
            if (cw & 1) {
                if (vp & 8) ca0 = vdupq_n_f32(cp[s->a[0]]);
                if (vp & 4) ca1 = vdupq_n_f32(cp[s->a[1]]);
                if (vp & 2) ca2 = vdupq_n_f32(cp[s->a[2]]);
                if (vp & 1) ca3 = vdupq_n_f32(cp[s->a[3]]);
            }
            if (cw & 2) {
                if (vp & 8) cb0 = vdupq_n_f32(cp[s->b[0]]);
                if (vp & 4) cb1 = vdupq_n_f32(cp[s->b[1]]);
                if (vp & 2) cb2 = vdupq_n_f32(cp[s->b[2]]);
                if (vp & 1) cb3 = vdupq_n_f32(cp[s->b[3]]);
            }
            if (cw & 4) {
                if (vp & 8) cc0 = vdupq_n_f32(cp[s->c[0]]);
                if (vp & 4) cc1 = vdupq_n_f32(cp[s->c[1]]);
                if (vp & 2) cc2 = vdupq_n_f32(cp[s->c[2]]);
                if (vp & 1) cc3 = vdupq_n_f32(cp[s->c[3]]);
            }
            for (int g = 0; g < groups; g++) {
                float32x4_t r0, r1, r2, r3;
                if (vp & 8) {
                    float32x4_t a = (cw & 1) ? ca0 : H2_ROW_AT(s->a[0]);
                    float32x4_t b = (cw & 2) ? cb0 : H2_ROW_AT(s->b[0]);
                    float32x4_t c = (cw & 4) ? cc0 : H2_ROW_AT(s->c[0]);
                    r0 = vaddq_f32(vmulq_f32(a, b), c);
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r0, r0));
                }
                if (vp & 4) {
                    float32x4_t a = (cw & 1) ? ca1 : H2_ROW_AT(s->a[1]);
                    float32x4_t b = (cw & 2) ? cb1 : H2_ROW_AT(s->b[1]);
                    float32x4_t c = (cw & 4) ? cc1 : H2_ROW_AT(s->c[1]);
                    r1 = vaddq_f32(vmulq_f32(a, b), c);
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                }
                if (vp & 2) {
                    float32x4_t a = (cw & 1) ? ca2 : H2_ROW_AT(s->a[2]);
                    float32x4_t b = (cw & 2) ? cb2 : H2_ROW_AT(s->b[2]);
                    float32x4_t c = (cw & 4) ? cc2 : H2_ROW_AT(s->c[2]);
                    r2 = vaddq_f32(vmulq_f32(a, b), c);
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r2, r2));
                }
                if (vp & 1) {
                    float32x4_t a = (cw & 1) ? ca3 : H2_ROW_AT(s->a[3]);
                    float32x4_t b = (cw & 2) ? cb3 : H2_ROW_AT(s->b[3]);
                    float32x4_t c = (cw & 4) ? cc3 : H2_ROW_AT(s->c[3]);
                    r3 = vaddq_f32(vmulq_f32(a, b), c);
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r3, r3));
                }
                h2_store_vec_g(rows, g, s, r0, r1, r2, r3);
            }
            continue;
        }

        /* ---- Register-resident MUL (no neg, inline const, zero stack buffer) ---- */
        case H2_OP_MUL_FAST: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            float const *cp = cw ? port_program_constant(s->const_index) : NULL;
            float32x4_t ca0, ca1, ca2, ca3, cb0, cb1, cb2, cb3;
            if (cw & 1) {
                if (vp & 8) ca0 = vdupq_n_f32(cp[s->a[0]]);
                if (vp & 4) ca1 = vdupq_n_f32(cp[s->a[1]]);
                if (vp & 2) ca2 = vdupq_n_f32(cp[s->a[2]]);
                if (vp & 1) ca3 = vdupq_n_f32(cp[s->a[3]]);
            }
            if (cw & 2) {
                if (vp & 8) cb0 = vdupq_n_f32(cp[s->b[0]]);
                if (vp & 4) cb1 = vdupq_n_f32(cp[s->b[1]]);
                if (vp & 2) cb2 = vdupq_n_f32(cp[s->b[2]]);
                if (vp & 1) cb3 = vdupq_n_f32(cp[s->b[3]]);
            }
            for (int g = 0; g < groups; g++) {
                float32x4_t r0, r1, r2, r3;
                if (vp & 8) {
                    r0 = vmulq_f32((cw & 1) ? ca0 : H2_ROW_AT(s->a[0]), (cw & 2) ? cb0 : H2_ROW_AT(s->b[0]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r0, r0));
                }
                if (vp & 4) {
                    r1 = vmulq_f32((cw & 1) ? ca1 : H2_ROW_AT(s->a[1]), (cw & 2) ? cb1 : H2_ROW_AT(s->b[1]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                }
                if (vp & 2) {
                    r2 = vmulq_f32((cw & 1) ? ca2 : H2_ROW_AT(s->a[2]), (cw & 2) ? cb2 : H2_ROW_AT(s->b[2]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r2, r2));
                }
                if (vp & 1) {
                    r3 = vmulq_f32((cw & 1) ? ca3 : H2_ROW_AT(s->a[3]), (cw & 2) ? cb3 : H2_ROW_AT(s->b[3]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r3, r3));
                }
                h2_store_vec_g(rows, g, s, r0, r1, r2, r3);
            }
            continue;
        }

        /* ---- Register-resident ADD (no neg, inline const, zero stack buffer) ---- */
        case H2_OP_ADD_FAST: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            float const *cp = cw ? port_program_constant(s->const_index) : NULL;
            float32x4_t ca0, ca1, ca2, ca3, cc0, cc1, cc2, cc3;
            if (cw & 1) {
                if (vp & 8) ca0 = vdupq_n_f32(cp[s->a[0]]);
                if (vp & 4) ca1 = vdupq_n_f32(cp[s->a[1]]);
                if (vp & 2) ca2 = vdupq_n_f32(cp[s->a[2]]);
                if (vp & 1) ca3 = vdupq_n_f32(cp[s->a[3]]);
            }
            if (cw & 4) {
                if (vp & 8) cc0 = vdupq_n_f32(cp[s->c[0]]);
                if (vp & 4) cc1 = vdupq_n_f32(cp[s->c[1]]);
                if (vp & 2) cc2 = vdupq_n_f32(cp[s->c[2]]);
                if (vp & 1) cc3 = vdupq_n_f32(cp[s->c[3]]);
            }
            for (int g = 0; g < groups; g++) {
                float32x4_t r0, r1, r2, r3;
                if (vp & 8) {
                    r0 = vaddq_f32((cw & 1) ? ca0 : H2_ROW_AT(s->a[0]), (cw & 4) ? cc0 : H2_ROW_AT(s->c[0]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r0, r0));
                }
                if (vp & 4) {
                    r1 = vaddq_f32((cw & 1) ? ca1 : H2_ROW_AT(s->a[1]), (cw & 4) ? cc1 : H2_ROW_AT(s->c[1]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                }
                if (vp & 2) {
                    r2 = vaddq_f32((cw & 1) ? ca2 : H2_ROW_AT(s->a[2]), (cw & 4) ? cc2 : H2_ROW_AT(s->c[2]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r2, r2));
                }
                if (vp & 1) {
                    r3 = vaddq_f32((cw & 1) ? ca3 : H2_ROW_AT(s->a[3]), (cw & 4) ? cc3 : H2_ROW_AT(s->c[3]));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r3, r3));
                }
                h2_store_vec_g(rows, g, s, r0, r1, r2, r3);
            }
            continue;
        }

        /* ---- Register-resident MOV (no neg, inline const, zero stack buffer) ---- */
        case H2_OP_MOV_FAST: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            if (cw & 1) {
                float const *cp = port_program_constant(s->const_index);
                float32x4_t r0 = (vp & 8) ? vdupq_n_f32(cp[s->a[0]]) : zero;
                float32x4_t r1 = (vp & 4) ? vdupq_n_f32(cp[s->a[1]]) : zero;
                float32x4_t r2 = (vp & 2) ? vdupq_n_f32(cp[s->a[2]]) : zero;
                float32x4_t r3 = (vp & 1) ? vdupq_n_f32(cp[s->a[3]]) : zero;
                for (int g = 0; g < groups; g++)
                    h2_store_vec_g(rows, g, s, r0, r1, r2, r3);
            } else {
                for (int g = 0; g < groups; g++) {
                    float32x4_t r0, r1, r2, r3;
                    if (vp & 8) r0 = H2_ROW_AT(s->a[0]);
                    if (vp & 4) r1 = H2_ROW_AT(s->a[1]);
                    if (vp & 2) r2 = H2_ROW_AT(s->a[2]);
                    if (vp & 1) r3 = H2_ROW_AT(s->a[3]);
                    h2_store_vec_g(rows, g, s, r0, r1, r2, r3);
                }
            }
            continue;
        }

        /* ---- Signed MAD/MUL/ADD/MOV (inline const, zero stack buffer) ---- */
        case H2_OP_MAD_SIGN:
        case H2_OP_MUL_SIGN:
        case H2_OP_ADD_SIGN:
        case H2_OP_MOV_SIGN: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            float const *cp = cw ? port_program_constant(s->const_index) : NULL;
            uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);
            float32x4_t ca[4], cb[4], cc[4];
            if (cw & 1) H2_PARTS(vp) ca[i] = h2_const_splat(cp, s->a[i], s->neg_mask & 1);
            if (cw & 2) H2_PARTS(vp) cb[i] = h2_const_splat(cp, s->b[i], s->neg_mask & 2);
            if (cw & 4) H2_PARTS(vp) cc[i] = h2_const_splat(cp, s->c[i], s->neg_mask & 4);
            for (int g = 0; g < groups; g++) {
                float32x4_t r[4];
                H2_PARTS(vp) {
                    float32x4_t a = (cw & 1) ? ca[i] : H2_XOR(H2_ROW_AT(s->a[i]), sa);
                    if (s->op == H2_OP_MOV_SIGN) {
                        r[i] = a;
                    } else if (s->op == H2_OP_ADD_SIGN) {
                        float32x4_t c = (cw & 4) ? cc[i] : H2_XOR(H2_ROW_AT(s->c[i]), sc);
                        r[i] = vaddq_f32(a, c);
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r[i], r[i]));
                    } else if (s->op == H2_OP_MUL_SIGN) {
                        float32x4_t b = (cw & 2) ? cb[i] : H2_XOR(H2_ROW_AT(s->b[i]), sb);
                        r[i] = vmulq_f32(a, b);
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r[i], r[i]));
                    } else {
                        float32x4_t b = (cw & 2) ? cb[i] : H2_XOR(H2_ROW_AT(s->b[i]), sb);
                        float32x4_t c = (cw & 4) ? cc[i] : H2_XOR(H2_ROW_AT(s->c[i]), sc);
                        r[i] = vaddq_f32(vmulq_f32(a, b), c);
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r[i], r[i]));
                    }
                }
                h2_store_vec_g(rows, g, s, r[0], r[1], r[2], r[3]);
            }
            continue;
        }

        /* ---- Comparisons / LEAST / MOST (inline const, zero stack buffer) ---- */
        case H2_OP_COMPARE: {
            uint8_t const vp = s->vparts;
            uint8_t const cw = s->const_which;
            float const *cp = cw ? port_program_constant(s->const_index) : NULL;
            uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
            float32x4_t ca[4], cb[4];
            if (cw & 1) H2_PARTS(vp) ca[i] = h2_const_splat(cp, s->a[i], s->neg_mask & 1);
            if (cw & 2) H2_PARTS(vp) cb[i] = h2_const_splat(cp, s->b[i], s->neg_mask & 2);
            for (int g = 0; g < groups; g++) {
                float32x4_t r[4];
                H2_PARTS(vp) {
                    float32x4_t a = (cw & 1) ? ca[i] : H2_XOR(H2_ROW_AT(s->a[i]), sa);
                    float32x4_t b = (cw & 2) ? cb[i] : H2_XOR(H2_ROW_AT(s->b[i]), sb);
                    if (s->vop == PORT_VECTOR_LEAST)
                        r[i] = vbslq_f32(vcltq_f32(a, b), a, b);
                    else if (s->vop == PORT_VECTOR_MOST)
                        r[i] = vbslq_f32(vcgeq_f32(a, b), a, b);
                    else if (s->vop == PORT_VECTOR_BELOW)
                        r[i] = vreinterpretq_f32_u32(vandq_u32(vcltq_f32(a, b), one_bits));
                    else
                        r[i] = vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(a, b), one_bits));
                }
                h2_store_vec_g(rows, g, s, r[0], r[1], r[2], r[3]);
            }
            continue;
        }

        /* ---- Pure scalar fast path (OVER, OVER_HELD, OVER_ROOT, MOVE) ---- */
        case H2_OP_SCALAR_FAST: {
            uint8_t const cw = s->const_which;
            float const *cp = (cw & 4) ? port_program_constant(s->const_index) : NULL;
            uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);
            if (s->sop == PORT_SCALAR_MOVE) {
                float32x4_t cc[4];
                if (cw & 4) H2_PARTS(s->sparts) cc[i] = h2_const_splat(cp, s->c[i], s->neg_mask & 4);
                for (int g = 0; g < groups; g++) {
                    float32x4_t r[4];
                    H2_PARTS(s->sparts) r[i] = (cw & 4) ? cc[i] : H2_XOR(H2_ROW_AT(s->c[i]), sc);
                    if (s->smask) {
                        port_row *sd = rows + s->srow;
                        if (s->smask & 8) sd[0][g] = (__m128)r[0];
                        if (s->smask & 4) sd[1][g] = (__m128)r[1];
                        if (s->smask & 2) sd[2][g] = (__m128)r[2];
                        if (s->smask & 1) sd[3][g] = (__m128)r[3];
                    }
                    if (s->omask) {
                        port_row *od = rows + s->orow;
                        if (s->omask & 8) od[0][g] = (__m128)r[0];
                        if (s->omask & 4) od[1][g] = (__m128)r[1];
                        if (s->omask & 2) od[2][g] = (__m128)r[2];
                        if (s->omask & 1) od[3][g] = (__m128)r[3];
                    }
                }
            } else {
                float32x4_t cc0 = (cw & 4) ? h2_const_splat(cp, s->c[0], s->neg_mask & 4) : zero;
                for (int g = 0; g < groups; g++) {
                    float32x4_t c0 = (cw & 4) ? cc0 : H2_XOR(H2_ROW_AT(s->c[0]), sc);
                    float32x4_t val;
                    if (s->sop == PORT_SCALAR_OVER)
                        val = vdivq_f32(one, c0);
                    else if (s->sop == PORT_SCALAR_OVER_HELD)
                        val = h2_row_rcc(c0);
                    else
                        val = vdivq_f32(one, vsqrtq_f32(vabsq_f32(c0)));
                    if (s->smask) {
                        port_row *sd = rows + s->srow;
                        if (s->smask & 8) sd[0][g] = (__m128)val;
                        if (s->smask & 4) sd[1][g] = (__m128)val;
                        if (s->smask & 2) sd[2][g] = (__m128)val;
                        if (s->smask & 1) sd[3][g] = (__m128)val;
                    }
                    if (s->omask) {
                        port_row *od = rows + s->orow;
                        if (s->omask & 8) od[0][g] = (__m128)val;
                        if (s->omask & 4) od[1][g] = (__m128)val;
                        if (s->omask & 2) od[2][g] = (__m128)val;
                        if (s->omask & 1) od[3][g] = (__m128)val;
                    }
                }
            }
            continue;
        }

        /* ---- Generic fallback (dual-issue, position/position_back, indexed const, POWER/LOG/LIGHT, DISTANCE, ADDRESS) ---- */
        default: {
            port_row vector[4], scalar[4];
            if (s->position) {
                for (int i = 0; i < 4; i++)
                    for (int g = 0; g < groups; g++)
                        rows[PORT_ROW_POSITION + i][g] = rows[PORT_ROW_OUTPUT + i][g];
            }
            if (s->constant_mode == 1) {
                float const *cp = port_program_constant(s->const_index);
                float32x4_t c0 = vdupq_n_f32(cp[0]);
                float32x4_t c1 = vdupq_n_f32(cp[1]);
                float32x4_t c2 = vdupq_n_f32(cp[2]);
                float32x4_t c3 = vdupq_n_f32(cp[3]);
                for (int g = 0; g < groups; g++) {
                    rows[PORT_ROW_CONSTANT + 0][g] = (__m128)c0;
                    rows[PORT_ROW_CONSTANT + 1][g] = (__m128)c1;
                    rows[PORT_ROW_CONSTANT + 2][g] = (__m128)c2;
                    rows[PORT_ROW_CONSTANT + 3][g] = (__m128)c3;
                }
            } else if (s->constant_mode == 2) {
                for (int g = 0; g < groups; g++) {
                    float address[4];
                    float const *lane[4];
                    vst1q_f32(address, (float32x4_t)rows[PORT_ROW_ADDRESS][g]);
                    for (int l = 0; l < 4; l++)
                        lane[l] = port_program_constant(s->const_index + port_address_step(address[l]));
                    h2_rows_from_lanes(rows + PORT_ROW_CONSTANT, g, lane[0], lane[1], lane[2], lane[3]);
                }
            }

            uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
            uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);
            #define H2_GA(i) H2_XOR(H2_ROW_AT(s->a[i]), sa)
            #define H2_GB(i) H2_XOR(H2_ROW_AT(s->b[i]), sb)
            #define H2_GC(i) H2_XOR(H2_ROW_AT(s->c[i]), sc)

            if (s->vop != PORT_VECTOR_NONE) {
                switch (s->vop) {
                case PORT_VECTOR_DOT3:
                case PORT_VECTOR_DOT_POINT:
                case PORT_VECTOR_DOT4:
                    if (s->vparts) {
                        for (int g = 0; g < groups; g++) {
                            float32x4_t sum = vaddq_f32(vmulq_f32(H2_GA(2), H2_GB(2)),
                                                        vaddq_f32(vmulq_f32(H2_GA(0), H2_GB(0)),
                                                                  vmulq_f32(H2_GA(1), H2_GB(1))));
                            if (s->vop == PORT_VECTOR_DOT4)
                                sum = vaddq_f32(vmulq_f32(H2_GA(3), H2_GB(3)), sum);
                            else if (s->vop == PORT_VECTOR_DOT_POINT)
                                sum = vaddq_f32(sum, H2_GB(3));
                            nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                            vector[0][g] = vector[1][g] = vector[2][g] = vector[3][g] = (__m128)sum;
                        }
                    }
                    break;
                case PORT_VECTOR_MULTIPLY_ADD:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++) {
                            float32x4_t r = vaddq_f32(vmulq_f32(H2_GA(i), H2_GB(i)), H2_GC(i));
                            nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                            vector[i][g] = (__m128)r;
                        }
                    break;
                case PORT_VECTOR_MULTIPLY:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++) {
                            float32x4_t r = vmulq_f32(H2_GA(i), H2_GB(i));
                            nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                            vector[i][g] = (__m128)r;
                        }
                    break;
                case PORT_VECTOR_ADD:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++) {
                            float32x4_t r = vaddq_f32(H2_GA(i), H2_GC(i));
                            nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                            vector[i][g] = (__m128)r;
                        }
                    break;
                case PORT_VECTOR_MOVE:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)H2_GA(i);
                    break;
                case PORT_VECTOR_DISTANCE:
                    for (int g = 0; g < groups; g++) {
                        float32x4_t r1 = vmulq_f32(H2_GA(1), H2_GB(1));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                        vector[0][g] = (__m128)one;
                        vector[1][g] = (__m128)r1;
                        vector[2][g] = (__m128)H2_GA(2);
                        vector[3][g] = (__m128)H2_GB(3);
                    }
                    break;
                case PORT_VECTOR_LEAST:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++) {
                            float32x4_t a = H2_GA(i), b = H2_GB(i);
                            vector[i][g] = (__m128)vbslq_f32(vcltq_f32(a, b), a, b);
                        }
                    break;
                case PORT_VECTOR_MOST:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++) {
                            float32x4_t a = H2_GA(i), b = H2_GB(i);
                            vector[i][g] = (__m128)vbslq_f32(vcgeq_f32(a, b), a, b);
                        }
                    break;
                case PORT_VECTOR_BELOW:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(vcltq_f32(H2_GA(i), H2_GB(i)), one_bits));
                    break;
                case PORT_VECTOR_NOT_BELOW:
                    H2_PARTS(s->vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(H2_GA(i), H2_GB(i)), one_bits));
                    break;
                case PORT_VECTOR_ADDRESS:
                    for (int g = 0; g < groups; g++) {
                        rows[PORT_ROW_ADDRESS][g] = (__m128)H2_GA(0);
                        vector[0][g] = vector[1][g] = vector[2][g] = vector[3][g] = (__m128)zero;
                    }
                    break;
                default:
                    break;
                }
            }

            if (s->sparts) {
                if (s->sop == PORT_SCALAR_MOVE) {
                    for (int g = 0; g < groups; g++)
                        for (int i = 0; i < 4; i++)
                            scalar[i][g] = (__m128)H2_GC(i);
                } else if (s->sop <= PORT_SCALAR_OVER_ROOT) {
                    for (int g = 0; g < groups; g++) {
                        float32x4_t const c = H2_GC(0);
                        float32x4_t val;
                        if (s->sop == PORT_SCALAR_OVER)
                            val = vdivq_f32(one, c);
                        else if (s->sop == PORT_SCALAR_OVER_HELD)
                            val = h2_row_rcc(c);
                        else
                            val = vdivq_f32(one, vsqrtq_f32(vabsq_f32(c)));
                        scalar[0][g] = scalar[1][g] = scalar[2][g] = scalar[3][g] = (__m128)val;
                    }
                } else {
                    int const exp_only = port_row_exponent_only(s->sop, s->sparts);
                    for (int g = 0; g < groups; g++) {
                        if (exp_only) {
                            __m128 exponent[4];
                            if (port_row_exponent(s->sop, s->sparts, (__m128)H2_GC(0), exponent)) {
                                for (int i = 0; i < 4; i++)
                                    scalar[i][g] = exponent[i];
                                continue;
                            }
                        }
                        float parts[4][4], lane[4], result[4][4];
                        for (int i = 0; i < 4; i++)
                            vst1q_f32(parts[i], H2_GC(i));
                        for (int l = 0; l < 4; l++) {
                            for (int i = 0; i < 4; i++)
                                lane[i] = parts[i][l];
                            port_program_scalar(s->sop, lane, result[l]);
                        }
                        h2_rows_from_lanes(scalar, g, result[0], result[1], result[2], result[3]);
                    }
                }
            }
            #undef H2_GA
            #undef H2_GB
            #undef H2_GC

            port_row *output = s->out_from_scalar ? scalar : vector;
            if (s->vmask) {
                H2_PARTS(s->vmask)
                    for (int g = 0; g < groups; g++)
                        rows[s->vrow + i][g] = vector[i][g];
            }
            if (s->smask) {
                H2_PARTS(s->smask)
                    for (int g = 0; g < groups; g++)
                        rows[s->srow + i][g] = scalar[i][g];
            }
            if (s->omask) {
                H2_PARTS(s->omask)
                    for (int g = 0; g < groups; g++)
                        rows[s->orow + i][g] = output[i][g];
            }
            if (s->position_back) {
                H2_PARTS(s->position_back)
                    for (int g = 0; g < groups; g++)
                        rows[PORT_ROW_OUTPUT + i][g] = rows[PORT_ROW_POSITION + i][g];
            }
            break;
        }
        }
    }

    if (__builtin_expect(vminvq_u32(nan_ok) == 0, 0)) {
        h2_vcode_again++;
        return 0;
    }
    h2_vcode_runs++;
    return 1;
}

int port_row_code_run(port_row rows[PORT_ROWS], int groups)
{
    if (__builtin_expect(groups == PORT_PROGRAM_GROUPS, 1))
        return h2_rows_run_fast(rows, PORT_PROGRAM_GROUPS);
    return h2_rows_run_fast(rows, groups);
}
