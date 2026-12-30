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
 *      - Speculatively runs all vector mul/add/mad/dot ops using 4-wide NEON
 *        with independent per-group NaN masks (`nan0..nan3`) combined once at
 *        the end of the block; any NaN returns 0 so graphics_program_rows.c
 *        transparently reruns that block through exact port_rows_begin +
 *        port_rows_loops.
 *      - 2-way 128-slot pure-data plan cache verified by full shader-word
 *        memcmp, register-resident inline constants, alias-checked direct
 *        64-byte row stores, and outlined cold fallback so the hot loop stays
 *        tiny and L1-icache resident with zero stack spills.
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
    H2_OP_END = 0,
    H2_OP_GENERIC,
    H2_OP_POS_IN,
    H2_OP_POS_OUT,
    /* Unswizzled const-B dot products writing 1 or 2 rows directly (no sign on A) */
    H2_OP_DOT4_CONST_B,
    H2_OP_DOT3_CONST_B,
    H2_OP_DPH_CONST_B,
    /* Zero-spill register-register dot products (lighting N.L, N.H, V.R) */
    H2_OP_DOT4_REG,
    H2_OP_DOT3_REG,
    /* Unswizzled indexed-constant bone-skinning dot products using PORT_ROW_WHOLE */
    H2_OP_DOT4_IDX_B,
    H2_OP_DOT3_IDX_B,
    H2_OP_DPH_IDX_B,
    /* General indexed-constant fast op (DOT4/DOT3/DPH/MAD/MUL/ADD/MOV, optional dual scalar MOVE) */
    H2_OP_INDEXED_FAST,
    /* Address register load (ARL): precomputes floored int32 step into PORT_ROW_WHOLE */
    H2_OP_ADDRESS,
    /* General single-issue dot products (optional inline constant & signs) */
    H2_OP_DOT4,
    H2_OP_DOT3,
    H2_OP_DPH,
    /* Alias-free 4-group-parallel register-resident elementwise ops */
    H2_OP_MAD_REG,      /* A*B + C, no const, no neg */
    H2_OP_MAD_CONST,    /* A*B + C, inline const and/or neg */
    H2_OP_MUL_REG,      /* A*B, no const, no neg */
    H2_OP_MUL_CONST,    /* A*B, inline const and/or neg */
    H2_OP_ADD_REG,      /* A+C, no const, no neg */
    H2_OP_ADD_CONST,    /* A+C, inline const and/or neg */
    H2_OP_MOV_FAST,     /* A, optional inline const / neg */
    /* Comparisons / min / max (alias-free) */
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
#define H2_MAX_PLAN_STEPS (PORT_PROGRAM_SLOTS * 4 + 2)

struct h2_cached_plan {
    int valid;
    uint64_t hash;
    DWORD steps;
    DWORD plan_steps;
    DWORD words[PORT_PROGRAM_SLOTS][4];
    struct port_row_shape shape;
    uint8_t needs_zero;
    uint8_t needs_addr;
    struct h2_fast_step plan[H2_MAX_PLAN_STEPS];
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

/* Check whether writing component i before reading component j (j > i) would
   overwrite an operand still needed by component j. */
static int h2_has_cross_comp_alias(struct port_row_step const *s, uint8_t cw, uint8_t reads_mask)
{
    for (int i = 0; i < 4; i++) {
        uint16_t w0 = (s->vector_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->vector_row + i) : 0xFFFFu;
        uint16_t w1 = (s->output_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->output_row + i) : 0xFFFFu;
        if (w0 == 0xFFFFu && w1 == 0xFFFFu)
            continue;
        for (int j = i + 1; j < 4; j++) {
            if (!(s->vector_parts & (8u >> j)))
                continue;
            if ((reads_mask & 1) && !(cw & 1) && (s->a[j] == w0 || s->a[j] == w1)) return 1;
            if ((reads_mask & 2) && !(cw & 2) && (s->b[j] == w0 || s->b[j] == w1)) return 1;
            if ((reads_mask & 4) && !(cw & 4) && (s->c[j] == w0 || s->c[j] == w1)) return 1;
        }
    }
    return 0;
}

static void h2_init_fast_step(struct h2_fast_step *f, struct port_row_step const *s, uint8_t cw)
{
    memset(f, 0, sizeof(*f));
    for (int i = 0; i < 4; i++) {
        f->a[i] = s->a[i];
        f->b[i] = s->b[i];
        f->c[i] = s->c[i];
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
    f->constant_mode = s->constant;
    if (h2_sign_is_neg(s->sign[0])) f->neg_mask |= 1;
    if (h2_sign_is_neg(s->sign[1])) f->neg_mask |= 2;
    if (h2_sign_is_neg(s->sign[2])) f->neg_mask |= 4;
    f->const_which = cw;
    f->op = H2_OP_GENERIC;
}

static void h2_classify_non_indexed(struct h2_fast_step *f, struct port_row_step const *s, uint8_t cw)
{
    if (s->vector_op == PORT_VECTOR_ADDRESS && s->scalar_parts == 0 &&
        s->vector_mask == 0 && s->output_mask == 0) {
        if (cw & 1)
            f->a[0] = (uint16_t)((s->a[0] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
        f->op = H2_OP_ADDRESS;
    } else if (s->vector_op != PORT_VECTOR_NONE && s->scalar_parts == 0 && s->vector_parts != 0) {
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
            } else if ((cw & 3) == 0 && (f->neg_mask & 3) == 0 &&
                       (s->vector_op == PORT_VECTOR_DOT3 || s->vector_op == PORT_VECTOR_DOT4)) {
                if (vc != -1 && oc != -1 && (vc >= 0 || oc >= 0)) {
                    if (vc >= 0) {
                        f->dst_row0 = (uint8_t)(s->vector_row + vc);
                        if (oc >= 0) f->dst_row1 = (uint8_t)(s->output_row + oc);
                    } else {
                        f->dst_row0 = (uint8_t)(s->output_row + oc);
                    }
                }
                f->op = (s->vector_op == PORT_VECTOR_DOT4) ? H2_OP_DOT4_REG : H2_OP_DOT3_REG;
            } else {
                f->op = (s->vector_op == PORT_VECTOR_DOT4) ? H2_OP_DOT4 :
                        (s->vector_op == PORT_VECTOR_DOT3) ? H2_OP_DOT3 :
                                                             H2_OP_DPH;
                if (cw & 1) for (int i = 0; i < 4; i++) f->a[i] = (uint16_t)((s->a[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                if (cw & 2) for (int i = 0; i < 4; i++) f->b[i] = (uint16_t)((s->b[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
            }
        } else {
            uint8_t reads_mask = 0;
            if (s->vector_op == PORT_VECTOR_MULTIPLY_ADD) reads_mask = 7;
            else if (s->vector_op == PORT_VECTOR_MULTIPLY || s->vector_op == PORT_VECTOR_LEAST ||
                     s->vector_op == PORT_VECTOR_MOST || s->vector_op == PORT_VECTOR_BELOW ||
                     s->vector_op == PORT_VECTOR_NOT_BELOW) reads_mask = 3;
            else if (s->vector_op == PORT_VECTOR_ADD) reads_mask = 5;
            else if (s->vector_op == PORT_VECTOR_MOVE) reads_mask = 1;

            if (reads_mask && !h2_has_cross_comp_alias(s, cw, reads_mask)) {
                if (cw & 1) for (int i = 0; i < 4; i++) f->a[i] = (uint16_t)((s->a[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                if (cw & 2) for (int i = 0; i < 4; i++) f->b[i] = (uint16_t)((s->b[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                if (cw & 4) for (int i = 0; i < 4; i++) f->c[i] = (uint16_t)((s->c[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                if (s->vector_op == PORT_VECTOR_MULTIPLY_ADD)
                    f->op = ((cw & 7) == 0 && (f->neg_mask & 7) == 0) ? H2_OP_MAD_REG : H2_OP_MAD_CONST;
                else if (s->vector_op == PORT_VECTOR_MULTIPLY)
                    f->op = ((cw & 3) == 0 && (f->neg_mask & 3) == 0) ? H2_OP_MUL_REG : H2_OP_MUL_CONST;
                else if (s->vector_op == PORT_VECTOR_ADD)
                    f->op = ((cw & 5) == 0 && (f->neg_mask & 5) == 0) ? H2_OP_ADD_REG : H2_OP_ADD_CONST;
                else if (s->vector_op == PORT_VECTOR_MOVE)
                    f->op = H2_OP_MOV_FAST;
                else
                    f->op = H2_OP_COMPARE;
            }
        }
    } else if (s->vector_op == PORT_VECTOR_NONE && s->scalar_parts != 0 &&
               s->scalar_op >= PORT_SCALAR_MOVE && s->scalar_op <= PORT_SCALAR_OVER_ROOT) {
        int sc_alias = 0;
        if (s->scalar_op == PORT_SCALAR_MOVE && !(cw & 4)) {
            for (int i = 0; i < 4; i++) {
                uint16_t w0 = (s->scalar_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->scalar_row + i) : 0xFFFFu;
                uint16_t w1 = (s->output_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->output_row + i) : 0xFFFFu;
                for (int j = i + 1; j < 4; j++)
                    if ((s->scalar_parts & (8u >> j)) && (s->c[j] == w0 || s->c[j] == w1))
                        sc_alias = 1;
            }
        }
        if (!sc_alias) {
            if (cw & 4) for (int i = 0; i < 4; i++) f->c[i] = (uint16_t)((s->c[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
            f->op = H2_OP_SCALAR_FAST;
        }
    }
}

/* Split a non-indexed dual-issue step (vector op + scalar op in the same NV2A slot)
   into two fast plan steps when their read/write sets allow a hazard-free serial order. */
static int h2_try_split_dual_issue(struct h2_fast_step *out0, struct h2_fast_step *out1,
                                   struct port_row_step const *s, uint8_t cw)
{
    if (s->constant == 2 || s->vector_op == PORT_VECTOR_NONE || s->scalar_parts == 0)
        return 0;
    if (s->vector_parts == 0 && s->vector_op != PORT_VECTOR_ADDRESS)
        return 0;

    struct port_row_step vs = *s;
    vs.scalar_op = PORT_SCALAR_NONE;
    vs.scalar_mask = 0;
    vs.scalar_parts = 0;
    if (s->output_from_scalar) {
        vs.output_mask = 0;
        vs.output_from_scalar = 0;
    }

    struct port_row_step ss = *s;
    ss.vector_op = PORT_VECTOR_NONE;
    ss.vector_mask = 0;
    ss.vector_parts = 0;
    if (!s->output_from_scalar)
        ss.output_mask = 0;

    uint16_t vw[8], sw[8];
    int nvw = 0, nsw = 0;
    for (int i = 0; i < 4; i++) {
        if (vs.vector_mask & (8u >> i)) vw[nvw++] = (uint16_t)PORT_ROW_PLACE(vs.vector_row + i);
        if (vs.output_mask & (8u >> i)) vw[nvw++] = (uint16_t)PORT_ROW_PLACE(vs.output_row + i);
        if (ss.scalar_mask & (8u >> i)) sw[nsw++] = (uint16_t)PORT_ROW_PLACE(ss.scalar_row + i);
        if (ss.output_mask & (8u >> i)) sw[nsw++] = (uint16_t)PORT_ROW_PLACE(ss.output_row + i);
    }

    /* Require disjoint write destinations so serial order preserves exact write precedence. */
    for (int i = 0; i < nvw; i++)
        for (int j = 0; j < nsw; j++)
            if (vw[i] == sw[j])
                return 0;

    int sca_reads_vec = 0;
    if (!(cw & 4)) {
        for (int j = 0; j < 4; j++) {
            if (ss.scalar_op != PORT_SCALAR_MOVE && j > 0)
                break;
            for (int i = 0; i < nvw; i++)
                if (ss.c[j] == vw[i])
                    sca_reads_vec = 1;
        }
    }

    int vec_reads_sca = 0;
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < nsw; i++) {
            if (!(cw & 1) && vs.a[j] == sw[i]) vec_reads_sca = 1;
            if (!(cw & 2) && vs.b[j] == sw[i]) vec_reads_sca = 1;
            if (!(cw & 4) && vs.c[j] == sw[i]) vec_reads_sca = 1;
        }
    }

    if (sca_reads_vec && vec_reads_sca)
        return 0;

    struct h2_fast_step vf, sf;
    h2_init_fast_step(&vf, &vs, cw);
    h2_classify_non_indexed(&vf, &vs, cw);
    if (vf.op == H2_OP_GENERIC)
        return 0;

    h2_init_fast_step(&sf, &ss, cw);
    h2_classify_non_indexed(&sf, &ss, cw);
    if (sf.op == H2_OP_GENERIC)
        return 0;

    if (!sca_reads_vec) {
        *out0 = vf;
        *out1 = sf;
    } else {
        *out0 = sf;
        *out1 = vf;
    }
    return 1;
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

    DWORD out_n = 0;
    for (DWORD n = 0; n < steps; n++) {
        struct port_row_step const *s = &port_row_steps[n];
        for (int i = 0; i < 4; i++) {
            if (h2_is_zero_place(s->a[i]) || h2_is_zero_place(s->b[i]) || h2_is_zero_place(s->c[i]))
                dst->needs_zero = 1;
        }
        if (s->constant == 2)
            dst->needs_addr = 1;

        uint8_t cw = 0;
        if (s->constant == 1 || s->constant == 2) {
            if (h2_is_const_place(s->a[0])) cw |= 1;
            if (h2_is_const_place(s->b[0])) cw |= 2;
            if (h2_is_const_place(s->c[0])) cw |= 4;
            if (s->constant == 2) cw |= 16;
        }

        if (s->position) {
            struct h2_fast_step *pin = &dst->plan[out_n++];
            memset(pin, 0, sizeof(*pin));
            pin->op = H2_OP_POS_IN;
        }

        struct h2_fast_step split0, split1;
        if (h2_try_split_dual_issue(&split0, &split1, s, cw)) {
            dst->plan[out_n++] = split0;
            dst->plan[out_n++] = split1;
        } else {
            struct h2_fast_step *f = &dst->plan[out_n++];
            h2_init_fast_step(f, s, cw);

            if (s->constant == 2 && s->vector_op != PORT_VECTOR_NONE && s->vector_parts != 0) {
                int is_dot = (s->vector_op == PORT_VECTOR_DOT4 ||
                              s->vector_op == PORT_VECTOR_DOT3 ||
                              s->vector_op == PORT_VECTOR_DOT_POINT);
                int scalar_ok = (s->scalar_parts == 0);
                if (!scalar_ok && s->scalar_op == PORT_SCALAR_MOVE && !s->output_from_scalar) {
                    /* Ensure scalar C reads do not alias any vector write or earlier scalar write. */
                    scalar_ok = 1;
                    if (!(cw & 4)) {
                        for (int i = 0; i < 4 && scalar_ok; i++) {
                            uint16_t vw = (s->vector_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->vector_row + i) : 0xFFFFu;
                            uint16_t ow = (s->output_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->output_row + i) : 0xFFFFu;
                            uint16_t sw = (s->scalar_mask & (8u >> i)) ? (uint16_t)PORT_ROW_PLACE(s->scalar_row + i) : 0xFFFFu;
                            for (int j = 0; j < 4; j++) {
                                if (!(s->scalar_parts & (8u >> j))) continue;
                                if (s->c[j] == vw || s->c[j] == ow) { scalar_ok = 0; break; }
                                if (j > i && s->c[j] == sw) { scalar_ok = 0; break; }
                            }
                        }
                    }
                }
                if (is_dot && scalar_ok && !(cw & 4)) {
                    int vc = s->vector_mask ? h2_single_mask_comp(s->vector_mask) : -2;
                    int oc = s->output_mask ? h2_single_mask_comp(s->output_mask) : -2;
                    int b_unswizzled = (cw & 2) && !(cw & 1) &&
                        s->b[0] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 0) &&
                        s->b[1] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 1) &&
                        s->b[2] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 2) &&
                        (s->vector_op == PORT_VECTOR_DOT3 || s->b[3] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 3));
                    int a_unswizzled = (cw & 1) && !(cw & 2) && s->vector_op != PORT_VECTOR_DOT_POINT &&
                        s->a[0] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 0) &&
                        s->a[1] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 1) &&
                        s->a[2] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 2) &&
                        (s->vector_op == PORT_VECTOR_DOT3 || s->a[3] == PORT_ROW_PLACE(PORT_ROW_CONSTANT + 3));
                    if (a_unswizzled && !(f->neg_mask & 2) && vc != -1 && oc != -1 && (vc >= 0 || oc >= 0)) {
                        for (int i = 0; i < 4; i++) {
                            uint16_t tmp = f->a[i]; f->a[i] = f->b[i]; f->b[i] = tmp;
                        }
                        uint8_t n0 = (f->neg_mask & 1) ? 2 : 0;
                        f->neg_mask = (uint8_t)((f->neg_mask & ~3u) | n0);
                        b_unswizzled = 1;
                    }
                    if (b_unswizzled && !(f->neg_mask & 1) && vc != -1 && oc != -1 && (vc >= 0 || oc >= 0)) {
                        if (vc >= 0) {
                            f->dst_row0 = (uint8_t)(s->vector_row + vc);
                            if (oc >= 0) f->dst_row1 = (uint8_t)(s->output_row + oc);
                        } else {
                            f->dst_row0 = (uint8_t)(s->output_row + oc);
                        }
                        f->op = (s->vector_op == PORT_VECTOR_DOT4) ? H2_OP_DOT4_IDX_B :
                                (s->vector_op == PORT_VECTOR_DOT3) ? H2_OP_DOT3_IDX_B :
                                                                     H2_OP_DPH_IDX_B;
                    }
                }
                if (f->op == H2_OP_GENERIC) {
                    uint8_t idx_reads = 0;
                    if (is_dot) idx_reads = 3;
                    else if (s->vector_op == PORT_VECTOR_MULTIPLY_ADD) idx_reads = 7;
                    else if (s->vector_op == PORT_VECTOR_MULTIPLY) idx_reads = 3;
                    else if (s->vector_op == PORT_VECTOR_ADD) idx_reads = 5;
                    else if (s->vector_op == PORT_VECTOR_MOVE) idx_reads = 1;

                    if (idx_reads && scalar_ok && (is_dot || !h2_has_cross_comp_alias(s, cw & 7, idx_reads))) {
                        if (cw & 1) for (int i = 0; i < 4; i++) f->a[i] = (uint16_t)((s->a[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                        if (cw & 2) for (int i = 0; i < 4; i++) f->b[i] = (uint16_t)((s->b[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                        if (cw & 4) for (int i = 0; i < 4; i++) f->c[i] = (uint16_t)((s->c[i] - PORT_ROW_PLACE(PORT_ROW_CONSTANT)) / (int)sizeof(port_row));
                        f->op = H2_OP_INDEXED_FAST;
                    }
                }
            } else if (s->constant != 2) {
                h2_classify_non_indexed(f, s, cw);
            }
        }
        if (s->position_back) {
            struct h2_fast_step *pout = &dst->plan[out_n++];
            memset(pout, 0, sizeof(*pout));
            pout->op = H2_OP_POS_OUT;
            pout->position_back = s->position_back;
        }
    }
    dst->plan[out_n].op = H2_OP_END;
    dst->plan_steps = out_n;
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

/* ---- Pure-NEON helpers ---- */

#define H2_INLINE static inline __attribute__((always_inline))
#define H2_RPTR(place) ((float32x4_t const *)((char const *)rows + (place)))
#define H2_ROW_AT(place, g) (*(float32x4_t const *)((char const *)rows + (place) + (int)sizeof(__m128) * (g)))
#define H2_XOR(v, s) vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), (s)))
#define H2_PARTS(mask) for (int i = 0; i < 4; i++) if ((mask) & (8u >> i))

H2_INLINE float32x4_t h2_neg4(float32x4_t v)
{
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), vdupq_n_u32(0x80000000u)));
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
    rows[0][g] = (__m128)vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
    rows[1][g] = (__m128)vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
    rows[2][g] = (__m128)vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
    rows[3][g] = (__m128)vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
}

H2_INLINE float32x4_t h2_row_rcc(float32x4_t x)
{
    float32x4_t const one = vdupq_n_f32(1.0f);
    float32x4_t const least = vdupq_n_f32(5.42101e-20f);
    float32x4_t const most = vdupq_n_f32(1.884467e19f);
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);
    float32x4_t const r = vdivq_f32(one, x);
    float32x4_t size = vabsq_f32(r);
    size = vbslq_f32(vcltq_f32(size, least), least, size);
    size = vbslq_f32(vcgtq_f32(size, most), most, size);
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(size), vandq_u32(vcltzq_f32(r), sign_bit)));
}

H2_INLINE void h2_copy_row_n(port_row *dst, port_row const *src, int groups)
{
    if (__builtin_expect(groups == PORT_PROGRAM_GROUPS, 1)) {
        float32x4_t r0 = ((float32x4_t const *)src)[0];
        float32x4_t r1 = ((float32x4_t const *)src)[1];
        float32x4_t r2 = ((float32x4_t const *)src)[2];
        float32x4_t r3 = ((float32x4_t const *)src)[3];
        ((float32x4_t *)dst)[0] = r0;
        ((float32x4_t *)dst)[1] = r1;
        ((float32x4_t *)dst)[2] = r2;
        ((float32x4_t *)dst)[3] = r3;
    } else {
        for (int g = 0; g < groups; g++)
            (*dst)[g] = (*src)[g];
    }
}

H2_INLINE int32x4_t h2_address_step4(float32x4_t a)
{
    uint32x4_t ok = vandq_u32(vcgtq_f32(a, vdupq_n_f32(-256.0f)), vcltq_f32(a, vdupq_n_f32(256.0f)));
    return vbslq_s32(ok, vcvtmq_s32_f32(a), vdupq_n_s32(-256));
}

/* ---- Outlined cold helpers (keep hot loop tiny & zero-spill!) ---- */

static __attribute__((noinline)) uint32x4_t h2_step_dot_idx_b(
    port_row * __restrict rows, int groups, struct h2_fast_step const * __restrict s, uint32x4_t nan_ok)
{
    float32x4_t const *a0 = H2_RPTR(s->a[0]);
    float32x4_t const *a1 = H2_RPTR(s->a[1]);
    float32x4_t const *a2 = H2_RPTR(s->a[2]);
    float32x4_t const *a3 = (s->op == H2_OP_DOT4_IDX_B) ? H2_RPTR(s->a[3]) : NULL;
    float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0];
    float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL;
    int32_t const base_idx = s->const_index;
    int const neg_b = (s->neg_mask & 2) != 0;

    for (int g = 0; g < groups; g++) {
        int32_t idx[4];
        vst1q_s32(idx, vreinterpretq_s32_f32((float32x4_t)rows[PORT_ROW_WHOLE][g]));
        float32x4_t sum;
        if (__builtin_expect(((idx[0] ^ idx[1]) | (idx[0] ^ idx[2]) | (idx[0] ^ idx[3])) == 0, 1)) {
            float32x4_t cv = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
            if (neg_b) cv = h2_neg4(cv);
            float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0);
            float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1);
            float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2);
            sum = vaddq_f32(p2, vaddq_f32(p0, p1));
            if (s->op == H2_OP_DOT4_IDX_B)
                sum = vaddq_f32(vmulq_laneq_f32(a3[g], cv, 3), sum);
            else if (s->op == H2_OP_DPH_IDX_B)
                sum = vaddq_f32(sum, vdupq_laneq_f32(cv, 3));
        } else {
            float32x4_t l0 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
            float32x4_t l1 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[1]));
            float32x4_t l2 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[2]));
            float32x4_t l3 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[3]));
            float32x4x2_t xy = vzipq_f32(l0, l1);
            float32x4x2_t zw = vzipq_f32(l2, l3);
            float32x4_t b0 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
            float32x4_t b1 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
            float32x4_t b2 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
            if (neg_b) { b0 = h2_neg4(b0); b1 = h2_neg4(b1); b2 = h2_neg4(b2); }
            sum = vaddq_f32(vmulq_f32(a2[g], b2), vaddq_f32(vmulq_f32(a0[g], b0), vmulq_f32(a1[g], b1)));
            if (s->op != H2_OP_DOT3_IDX_B) {
                float32x4_t b3 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
                if (neg_b) b3 = h2_neg4(b3);
                if (s->op == H2_OP_DOT4_IDX_B)
                    sum = vaddq_f32(vmulq_f32(a3[g], b3), sum);
                else
                    sum = vaddq_f32(sum, b3);
            }
        }
        nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
        d0[g] = sum;
        if (d1) d1[g] = sum;
    }
    if (__builtin_expect(s->smask != 0, 0)) {
        uint32x4_t const sc = (s->neg_mask & 4) ? vdupq_n_u32(0x80000000u) : vdupq_n_u32(0);
        H2_PARTS(s->smask) {
            float32x4_t const *pc = H2_RPTR(s->c[i]);
            float32x4_t *sd = (float32x4_t *)rows[s->srow + i];
            for (int g = 0; g < groups; g++)
                sd[g] = H2_XOR(pc[g], sc);
        }
    }
    return nan_ok;
}

H2_INLINE void h2_load_idx4(port_row const * __restrict rows, int g, int32_t base_idx,
                            float32x4_t *c0, float32x4_t *c1, float32x4_t *c2, float32x4_t *c3)
{
    int32_t idx[4];
    vst1q_s32(idx, vreinterpretq_s32_f32((float32x4_t)rows[PORT_ROW_WHOLE][g]));
    if (__builtin_expect(((idx[0] ^ idx[1]) | (idx[0] ^ idx[2]) | (idx[0] ^ idx[3])) == 0, 1)) {
        float32x4_t cv = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
        *c0 = vdupq_laneq_f32(cv, 0);
        *c1 = vdupq_laneq_f32(cv, 1);
        *c2 = vdupq_laneq_f32(cv, 2);
        *c3 = vdupq_laneq_f32(cv, 3);
    } else {
        float32x4_t l0 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
        float32x4_t l1 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[1]));
        float32x4_t l2 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[2]));
        float32x4_t l3 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[3]));
        float32x4x2_t xy = vzipq_f32(l0, l1);
        float32x4x2_t zw = vzipq_f32(l2, l3);
        *c0 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
        *c1 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0])));
        *c2 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
        *c3 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1])));
    }
}

static __attribute__((noinline)) uint32x4_t h2_step_indexed_fast(
    port_row * __restrict rows, int groups, struct h2_fast_step const * __restrict s, uint32x4_t nan_ok)
{
    uint8_t const cw = s->const_which;
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);
    uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
    uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
    uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);
    int32_t const base_idx = s->const_index;

    /* Fast path for common bone-skinning unswizzled MAD/MUL where constant is A or B (no neg on A/B):
       uses vmulq_laneq_f32 directly on uniform-bone groups with zero cvals[] stack spill. */
    if (__builtin_expect((s->vop == PORT_VECTOR_MULTIPLY_ADD || s->vop == PORT_VECTOR_MULTIPLY) &&
                         ((cw & 7) == 1 || (cw & 7) == 2) && s->smask == 0 && (s->neg_mask & 7) == 0, 1)) {
        int const const_is_a = (cw & 1) != 0;
        uint16_t const *csw = const_is_a ? s->a : s->b;
        uint16_t const *reg = const_is_a ? s->b : s->a;
        if (csw[0] == 0 && csw[1] == 1 && csw[2] == 2 && csw[3] == 3) {
            int const is_mad = (s->vop == PORT_VECTOR_MULTIPLY_ADD);
            for (int g = 0; g < groups; g++) {
                int32_t idx[4];
                vst1q_s32(idx, vreinterpretq_s32_f32((float32x4_t)rows[PORT_ROW_WHOLE][g]));
                if (__builtin_expect(((idx[0] ^ idx[1]) | (idx[0] ^ idx[2]) | (idx[0] ^ idx[3])) == 0, 1)) {
                    float32x4_t cv = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
                    #define H2_LANE_COMP(k) do { \
                        if (s->vparts & (8u >> (k))) { \
                            float32x4_t p = vmulq_laneq_f32(H2_ROW_AT(reg[k], g), cv, k); \
                            float32x4_t r = is_mad ? vaddq_f32(p, H2_ROW_AT(s->c[k], g)) : p; \
                            nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r)); \
                            if (s->vmask & (8u >> (k))) rows[s->vrow + (k)][g] = (__m128)r; \
                            if (s->omask & (8u >> (k))) rows[s->orow + (k)][g] = (__m128)r; \
                        } \
                    } while (0)
                    H2_LANE_COMP(0);
                    H2_LANE_COMP(1);
                    H2_LANE_COMP(2);
                    H2_LANE_COMP(3);
                    #undef H2_LANE_COMP
                } else {
                    float32x4_t l0 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[0]));
                    float32x4_t l1 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[1]));
                    float32x4_t l2 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[2]));
                    float32x4_t l3 = vld1q_f32(port_program_constant((long)base_idx + (long)idx[3]));
                    float32x4x2_t xy = vzipq_f32(l0, l1);
                    float32x4x2_t zw = vzipq_f32(l2, l3);
                    float32x4_t const cc[4] = {
                        vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0]))),
                        vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[0]), vreinterpretq_f64_f32(zw.val[0]))),
                        vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1]))),
                        vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(xy.val[1]), vreinterpretq_f64_f32(zw.val[1]))),
                    };
                    H2_PARTS(s->vparts) {
                        float32x4_t p = vmulq_f32(H2_ROW_AT(reg[i], g), cc[i]);
                        float32x4_t r = is_mad ? vaddq_f32(p, H2_ROW_AT(s->c[i], g)) : p;
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                        if (s->vmask & (8u >> i)) rows[s->vrow + i][g] = (__m128)r;
                        if (s->omask & (8u >> i)) rows[s->orow + i][g] = (__m128)r;
                    }
                }
            }
            return nan_ok;
        }
    }

    for (int g = 0; g < groups; g++) {
        float32x4_t c0, c1, c2, c3;
        h2_load_idx4(rows, g, base_idx, &c0, &c1, &c2, &c3);
        float32x4_t const cvals[4] = { c0, c1, c2, c3 };
        #define H2_IA(i) H2_XOR(((cw & 1) ? cvals[s->a[i]] : H2_ROW_AT(s->a[i], g)), sa)
        #define H2_IB(i) H2_XOR(((cw & 2) ? cvals[s->b[i]] : H2_ROW_AT(s->b[i], g)), sb)
        #define H2_IC(i) H2_XOR(((cw & 4) ? cvals[s->c[i]] : H2_ROW_AT(s->c[i], g)), sc)

        if (s->vop == PORT_VECTOR_DOT4 || s->vop == PORT_VECTOR_DOT3 || s->vop == PORT_VECTOR_DOT_POINT) {
            float32x4_t sum = vaddq_f32(vmulq_f32(H2_IA(2), H2_IB(2)),
                              vaddq_f32(vmulq_f32(H2_IA(0), H2_IB(0)), vmulq_f32(H2_IA(1), H2_IB(1))));
            if (s->vop == PORT_VECTOR_DOT4)
                sum = vaddq_f32(vmulq_f32(H2_IA(3), H2_IB(3)), sum);
            else if (s->vop == PORT_VECTOR_DOT_POINT)
                sum = vaddq_f32(sum, H2_IB(3));
            nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
            if (s->vmask) { H2_PARTS(s->vmask) rows[s->vrow + i][g] = (__m128)sum; }
            if (s->omask) { H2_PARTS(s->omask) rows[s->orow + i][g] = (__m128)sum; }
        } else if (s->vop == PORT_VECTOR_MULTIPLY_ADD) {
            H2_PARTS(s->vparts) {
                float32x4_t r = vaddq_f32(vmulq_f32(H2_IA(i), H2_IB(i)), H2_IC(i));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                if (s->vmask & (8u >> i)) rows[s->vrow + i][g] = (__m128)r;
                if (s->omask & (8u >> i)) rows[s->orow + i][g] = (__m128)r;
            }
        } else if (s->vop == PORT_VECTOR_MULTIPLY) {
            H2_PARTS(s->vparts) {
                float32x4_t r = vmulq_f32(H2_IA(i), H2_IB(i));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                if (s->vmask & (8u >> i)) rows[s->vrow + i][g] = (__m128)r;
                if (s->omask & (8u >> i)) rows[s->orow + i][g] = (__m128)r;
            }
        } else if (s->vop == PORT_VECTOR_ADD) {
            H2_PARTS(s->vparts) {
                float32x4_t r = vaddq_f32(H2_IA(i), H2_IC(i));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                if (s->vmask & (8u >> i)) rows[s->vrow + i][g] = (__m128)r;
                if (s->omask & (8u >> i)) rows[s->orow + i][g] = (__m128)r;
            }
        } else if (s->vop == PORT_VECTOR_MOVE) {
            H2_PARTS(s->vparts) {
                float32x4_t r = H2_IA(i);
                if (s->vmask & (8u >> i)) rows[s->vrow + i][g] = (__m128)r;
                if (s->omask & (8u >> i)) rows[s->orow + i][g] = (__m128)r;
            }
        }
        if (s->smask) {
            H2_PARTS(s->smask) rows[s->srow + i][g] = (__m128)H2_IC(i);
        }
        #undef H2_IA
        #undef H2_IB
        #undef H2_IC
    }
    return nan_ok;
}

static __attribute__((noinline)) uint32x4_t h2_step_generic(
    port_row * __restrict rows, int groups, struct h2_fast_step const * __restrict s, uint32x4_t nan_ok)
{
    port_row vector[4], scalar[4];
    float32x4_t const one = vdupq_n_f32(1.0f);
    float32x4_t const zero = vdupq_n_f32(0.0f);
    uint32x4_t const one_bits = vreinterpretq_u32_f32(one);
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);

    /* s->position / s->position_back are handled inline in h2_rows_run_hot around switch(s->op). */
    if (s->constant_mode == 1) {
        float const *cp = port_program_constant(s->const_index);
        float32x4_t c0 = vdupq_n_f32(cp[0]), c1 = vdupq_n_f32(cp[1]);
        float32x4_t c2 = vdupq_n_f32(cp[2]), c3 = vdupq_n_f32(cp[3]);
        for (int g = 0; g < groups; g++) {
            rows[PORT_ROW_CONSTANT + 0][g] = (__m128)c0;
            rows[PORT_ROW_CONSTANT + 1][g] = (__m128)c1;
            rows[PORT_ROW_CONSTANT + 2][g] = (__m128)c2;
            rows[PORT_ROW_CONSTANT + 3][g] = (__m128)c3;
        }
    } else if (s->constant_mode == 2) {
        int32_t const base_idx = s->const_index;
        for (int g = 0; g < groups; g++) {
            int32_t idx[4];
            vst1q_s32(idx, vreinterpretq_s32_f32((float32x4_t)rows[PORT_ROW_WHOLE][g]));
            if (__builtin_expect(((idx[0] ^ idx[1]) | (idx[0] ^ idx[2]) | (idx[0] ^ idx[3])) == 0, 1)) {
                float const *cp = port_program_constant((long)base_idx + (long)idx[0]);
                rows[PORT_ROW_CONSTANT + 0][g] = (__m128)vdupq_n_f32(cp[0]);
                rows[PORT_ROW_CONSTANT + 1][g] = (__m128)vdupq_n_f32(cp[1]);
                rows[PORT_ROW_CONSTANT + 2][g] = (__m128)vdupq_n_f32(cp[2]);
                rows[PORT_ROW_CONSTANT + 3][g] = (__m128)vdupq_n_f32(cp[3]);
            } else {
                h2_rows_from_lanes(rows + PORT_ROW_CONSTANT, g,
                    port_program_constant((long)base_idx + (long)idx[0]),
                    port_program_constant((long)base_idx + (long)idx[1]),
                    port_program_constant((long)base_idx + (long)idx[2]),
                    port_program_constant((long)base_idx + (long)idx[3]));
            }
        }
    }

    uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
    uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);
    uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);
    #define H2_GA(i, g) H2_XOR(H2_ROW_AT(s->a[i], g), sa)
    #define H2_GB(i, g) H2_XOR(H2_ROW_AT(s->b[i], g), sb)
    #define H2_GC(i, g) H2_XOR(H2_ROW_AT(s->c[i], g), sc)

    if (s->vop != PORT_VECTOR_NONE) {
        switch (s->vop) {
        case PORT_VECTOR_DOT3:
        case PORT_VECTOR_DOT_POINT:
        case PORT_VECTOR_DOT4:
            if (s->vparts) {
                for (int g = 0; g < groups; g++) {
                    float32x4_t sum = vaddq_f32(vmulq_f32(H2_GA(2, g), H2_GB(2, g)),
                                                vaddq_f32(vmulq_f32(H2_GA(0, g), H2_GB(0, g)),
                                                          vmulq_f32(H2_GA(1, g), H2_GB(1, g))));
                    if (s->vop == PORT_VECTOR_DOT4)
                        sum = vaddq_f32(vmulq_f32(H2_GA(3, g), H2_GB(3, g)), sum);
                    else if (s->vop == PORT_VECTOR_DOT_POINT)
                        sum = vaddq_f32(sum, H2_GB(3, g));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                    vector[0][g] = vector[1][g] = vector[2][g] = vector[3][g] = (__m128)sum;
                }
            }
            break;
        case PORT_VECTOR_MULTIPLY_ADD:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++) {
                    float32x4_t r = vaddq_f32(vmulq_f32(H2_GA(i, g), H2_GB(i, g)), H2_GC(i, g));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                    vector[i][g] = (__m128)r;
                }
            break;
        case PORT_VECTOR_MULTIPLY:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++) {
                    float32x4_t r = vmulq_f32(H2_GA(i, g), H2_GB(i, g));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                    vector[i][g] = (__m128)r;
                }
            break;
        case PORT_VECTOR_ADD:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++) {
                    float32x4_t r = vaddq_f32(H2_GA(i, g), H2_GC(i, g));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                    vector[i][g] = (__m128)r;
                }
            break;
        case PORT_VECTOR_MOVE:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++)
                    vector[i][g] = (__m128)H2_GA(i, g);
            break;
        case PORT_VECTOR_DISTANCE:
            for (int g = 0; g < groups; g++) {
                float32x4_t r1 = vmulq_f32(H2_GA(1, g), H2_GB(1, g));
                nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                vector[0][g] = (__m128)one;
                vector[1][g] = (__m128)r1;
                vector[2][g] = (__m128)H2_GA(2, g);
                vector[3][g] = (__m128)H2_GB(3, g);
            }
            break;
        case PORT_VECTOR_LEAST:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++) {
                    float32x4_t a = H2_GA(i, g), b = H2_GB(i, g);
                    vector[i][g] = (__m128)vbslq_f32(vcltq_f32(a, b), a, b);
                }
            break;
        case PORT_VECTOR_MOST:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++) {
                    float32x4_t a = H2_GA(i, g), b = H2_GB(i, g);
                    vector[i][g] = (__m128)vbslq_f32(vcgeq_f32(a, b), a, b);
                }
            break;
        case PORT_VECTOR_BELOW:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++)
                    vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(vcltq_f32(H2_GA(i, g), H2_GB(i, g)), one_bits));
            break;
        case PORT_VECTOR_NOT_BELOW:
            H2_PARTS(s->vparts)
                for (int g = 0; g < groups; g++)
                    vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(H2_GA(i, g), H2_GB(i, g)), one_bits));
            break;
        case PORT_VECTOR_ADDRESS:
            for (int g = 0; g < groups; g++) {
                float32x4_t a = H2_GA(0, g);
                rows[PORT_ROW_ADDRESS][g] = (__m128)a;
                rows[PORT_ROW_WHOLE][g] = (__m128)vreinterpretq_f32_s32(h2_address_step4(a));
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
                    scalar[i][g] = (__m128)H2_GC(i, g);
        } else if (s->sop <= PORT_SCALAR_OVER_ROOT) {
            for (int g = 0; g < groups; g++) {
                float32x4_t const c = H2_GC(0, g);
                float32x4_t val = (s->sop == PORT_SCALAR_OVER) ? vdivq_f32(one, c) :
                                  (s->sop == PORT_SCALAR_OVER_HELD) ? h2_row_rcc(c) :
                                  vdivq_f32(one, vsqrtq_f32(vabsq_f32(c)));
                scalar[0][g] = scalar[1][g] = scalar[2][g] = scalar[3][g] = (__m128)val;
            }
        } else {
            int const exp_only = port_row_exponent_only(s->sop, s->sparts);
            for (int g = 0; g < groups; g++) {
                if (exp_only) {
                    __m128 exponent[4];
                    if (port_row_exponent(s->sop, s->sparts, (__m128)H2_GC(0, g), exponent)) {
                        for (int i = 0; i < 4; i++)
                            scalar[i][g] = exponent[i];
                        continue;
                    }
                }
                float parts[4][4], lane[4], result[4][4];
                for (int i = 0; i < 4; i++)
                    vst1q_f32(parts[i], H2_GC(i, g));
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
            h2_copy_row_n(&rows[s->vrow + i], &vector[i], groups);
    }
    if (s->smask) {
        H2_PARTS(s->smask)
            h2_copy_row_n(&rows[s->srow + i], &scalar[i], groups);
    }
    if (s->omask) {
        H2_PARTS(s->omask)
            h2_copy_row_n(&rows[s->orow + i], &output[i], groups);
    }
    return nan_ok;
}

static __attribute__((noinline)) void h2_step_compare(
    port_row * __restrict rows, int groups, struct h2_fast_step const * __restrict s)
{
    uint8_t const vp = s->vparts;
    uint8_t const cw = s->const_which;
    float const *cp = cw ? port_program_constant(s->const_index) : NULL;
    uint32x4_t const one_bits = vreinterpretq_u32_f32(vdupq_n_f32(1.0f));
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);
    uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0);
    uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0);

    H2_PARTS(vp) {
        float32x4_t ca = (cw & 1) ? h2_const_splat(cp, s->a[i], s->neg_mask & 1) : vdupq_n_f32(0.0f);
        float32x4_t cb = (cw & 2) ? h2_const_splat(cp, s->b[i], s->neg_mask & 2) : vdupq_n_f32(0.0f);
        float32x4_t const *pa = (cw & 1) ? NULL : H2_RPTR(s->a[i]);
        float32x4_t const *pb = (cw & 2) ? NULL : H2_RPTR(s->b[i]);
        float32x4_t *vd = (s->vmask & (8u >> i)) ? (float32x4_t *)rows[s->vrow + i] : NULL;
        float32x4_t *od = (s->omask & (8u >> i)) ? (float32x4_t *)rows[s->orow + i] : NULL;
        for (int g = 0; g < groups; g++) {
            float32x4_t a = pa ? H2_XOR(pa[g], sa) : ca;
            float32x4_t b = pb ? H2_XOR(pb[g], sb) : cb;
            float32x4_t r;
            if (s->vop == PORT_VECTOR_LEAST)
                r = vbslq_f32(vcltq_f32(a, b), a, b);
            else if (s->vop == PORT_VECTOR_MOST)
                r = vbslq_f32(vcgeq_f32(a, b), a, b);
            else if (s->vop == PORT_VECTOR_BELOW)
                r = vreinterpretq_f32_u32(vandq_u32(vcltq_f32(a, b), one_bits));
            else
                r = vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(a, b), one_bits));
            if (vd) vd[g] = r;
            if (od) od[g] = r;
        }
    }
}

static __attribute__((noinline)) void h2_step_scalar_fast(
    port_row * __restrict rows, int groups, struct h2_fast_step const * __restrict s)
{
    uint8_t const cw = s->const_which;
    float const *cp = (cw & 4) ? port_program_constant(s->const_index) : NULL;
    float32x4_t const one = vdupq_n_f32(1.0f);
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u);
    uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0);

    if (s->sop == PORT_SCALAR_MOVE) {
        H2_PARTS(s->sparts) {
            float32x4_t cc = (cw & 4) ? h2_const_splat(cp, s->c[i], s->neg_mask & 4) : vdupq_n_f32(0.0f);
            float32x4_t const *pc = (cw & 4) ? NULL : H2_RPTR(s->c[i]);
            float32x4_t *sd = (s->smask & (8u >> i)) ? (float32x4_t *)rows[s->srow + i] : NULL;
            float32x4_t *od = (s->omask & (8u >> i)) ? (float32x4_t *)rows[s->orow + i] : NULL;
            for (int g = 0; g < groups; g++) {
                float32x4_t r = pc ? H2_XOR(pc[g], sc) : cc;
                if (sd) sd[g] = r;
                if (od) od[g] = r;
            }
        }
        return;
    }

    float32x4_t cc0 = (cw & 4) ? h2_const_splat(cp, s->c[0], s->neg_mask & 4) : vdupq_n_f32(0.0f);
    float32x4_t const *pc0 = (cw & 4) ? NULL : H2_RPTR(s->c[0]);
    for (int g = 0; g < groups; g++) {
        float32x4_t c0 = pc0 ? H2_XOR(pc0[g], sc) : cc0;
        float32x4_t val = (s->sop == PORT_SCALAR_OVER) ? vdivq_f32(one, c0) :
                          (s->sop == PORT_SCALAR_OVER_HELD) ? h2_row_rcc(c0) :
                          vdivq_f32(one, vsqrtq_f32(vabsq_f32(c0)));
        if (s->smask) {
            H2_PARTS(s->smask) rows[s->srow + i][g] = (__m128)val;
        }
        if (s->omask) {
            H2_PARTS(s->omask) rows[s->orow + i][g] = (__m128)val;
        }
    }
}

/* ---- Compact L1-icache-resident hot evaluator ---- */

H2_INLINE void h2_rows_init(port_row * __restrict rows, int groups, struct h2_cached_plan const * __restrict plan)
{
    float32x4_t const zero = vdupq_n_f32(0.0f);
    float32x4_t const one = vdupq_n_f32(1.0f);
    if (__builtin_expect(plan->needs_addr, 0)) {
        for (int g = 0; g < groups; g++) {
            rows[PORT_ROW_ADDRESS][g] = (__m128)zero;
            rows[PORT_ROW_WHOLE][g] = (__m128)zero;
        }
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
        float32x4_t *d = (float32x4_t *)rows[plan->shape.zeros[i]];
        for (int g = 0; g < groups; g++) d[g] = zero;
    }
    int const oc = plan->shape.one_count;
    for (int i = 0; i < oc; i++) {
        float32x4_t *d = (float32x4_t *)rows[plan->shape.ones[i]];
        for (int g = 0; g < groups; g++) d[g] = one;
    }
}

H2_INLINE void h2_store_row(port_row * __restrict rows, struct h2_fast_step const * __restrict s,
                            int i, int groups, float32x4_t const r[PORT_PROGRAM_GROUPS])
{
    if (__builtin_expect(s->omask == 0, 1)) {
        float32x4_t *vd = (float32x4_t *)rows[s->vrow + i];
        for (int g = 0; g < groups; g++) vd[g] = r[g];
        return;
    }
    uint8_t const bit = (uint8_t)(8u >> i);
    if (s->vmask & bit) {
        float32x4_t *vd = (float32x4_t *)rows[s->vrow + i];
        for (int g = 0; g < groups; g++) vd[g] = r[g];
    }
    if (s->omask & bit) {
        float32x4_t *od = (float32x4_t *)rows[s->orow + i];
        for (int g = 0; g < groups; g++) od[g] = r[g];
    }
}

#define H2_DEFINE_RUNNER(FN_NAME, PARAMS, GROUPS_EXPR) \
static __attribute__((noinline)) int FN_NAME PARAMS \
{ \
    int const groups = (GROUPS_EXPR); \
    struct h2_cached_plan const * __restrict plan = h2_cur_plan; \
    h2_rows_init(rows, groups, plan); \
 \
    uint32x4_t nan_ok[PORT_PROGRAM_GROUPS]; \
    for (int g = 0; g < groups; g++) \
        nan_ok[g] = vdupq_n_u32(0xFFFFFFFFu); \
    uint32x4_t const sign_bit = vdupq_n_u32(0x80000000u); \
 \
    static void const *const jt[] = { \
        [H2_OP_END]          = &&L_END, \
        [H2_OP_GENERIC]      = &&L_GENERIC, \
        [H2_OP_POS_IN]       = &&L_POS_IN, \
        [H2_OP_POS_OUT]      = &&L_POS_OUT, \
        [H2_OP_DOT4_CONST_B] = &&L_DOT4_CONST_B, \
        [H2_OP_DOT3_CONST_B] = &&L_DOT3_CONST_B, \
        [H2_OP_DPH_CONST_B]  = &&L_DPH_CONST_B, \
        [H2_OP_DOT4_REG]     = &&L_DOT4_REG, \
        [H2_OP_DOT3_REG]     = &&L_DOT3_REG, \
        [H2_OP_DOT4_IDX_B]   = &&L_DOT_IDX_B, \
        [H2_OP_DOT3_IDX_B]   = &&L_DOT_IDX_B, \
        [H2_OP_DPH_IDX_B]    = &&L_DOT_IDX_B, \
        [H2_OP_INDEXED_FAST] = &&L_INDEXED_FAST, \
        [H2_OP_ADDRESS]      = &&L_ADDRESS, \
        [H2_OP_DOT4]         = &&L_DOT_GEN, \
        [H2_OP_DOT3]         = &&L_DOT_GEN, \
        [H2_OP_DPH]          = &&L_DOT_GEN, \
        [H2_OP_MAD_REG]      = &&L_MAD_REG, \
        [H2_OP_MAD_CONST]    = &&L_MAD_CONST, \
        [H2_OP_MUL_REG]      = &&L_MUL_REG, \
        [H2_OP_MUL_CONST]    = &&L_MUL_CONST, \
        [H2_OP_ADD_REG]      = &&L_ADD_REG, \
        [H2_OP_ADD_CONST]    = &&L_ADD_CONST, \
        [H2_OP_MOV_FAST]     = &&L_MOV_FAST, \
        [H2_OP_COMPARE]      = &&L_COMPARE, \
        [H2_OP_SCALAR_FAST]  = &&L_SCALAR_FAST, \
    }; \
 \
    struct h2_fast_step const * __restrict s = plan->plan; \
    goto *jt[s->op]; \
 \
    L_POS_IN: { \
        for (int i = 0; i < 4; i++) \
            h2_copy_row_n(&rows[PORT_ROW_POSITION + i], &rows[PORT_ROW_OUTPUT + i], groups); \
        s++; goto *jt[s->op]; \
    } \
 \
    L_POS_OUT: { \
        H2_PARTS(s->position_back) \
            h2_copy_row_n(&rows[PORT_ROW_OUTPUT + i], &rows[PORT_ROW_POSITION + i], groups); \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT4_CONST_B: { \
        float32x4_t cv = vld1q_f32(port_program_constant(s->const_index)); \
        if (s->neg_mask & 2) cv = h2_neg4(cv); \
        float32x4_t const *a0 = H2_RPTR(s->a[0]); \
        float32x4_t const *a1 = H2_RPTR(s->a[1]); \
        float32x4_t const *a2 = H2_RPTR(s->a[2]); \
        float32x4_t const *a3 = H2_RPTR(s->a[3]); \
        float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0]; \
        float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL; \
        if (__builtin_expect(d1 == NULL, 1)) { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t p3 = vmulq_laneq_f32(a3[g], cv, 3); \
                float32x4_t sum = vaddq_f32(p3, vaddq_f32(p2, vaddq_f32(p0, p1))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; \
            } \
        } else { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t p3 = vmulq_laneq_f32(a3[g], cv, 3); \
                float32x4_t sum = vaddq_f32(p3, vaddq_f32(p2, vaddq_f32(p0, p1))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; d1[g] = sum; \
            } \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT3_CONST_B: { \
        float32x4_t cv = vld1q_f32(port_program_constant(s->const_index)); \
        if (s->neg_mask & 2) cv = h2_neg4(cv); \
        float32x4_t const *a0 = H2_RPTR(s->a[0]); \
        float32x4_t const *a1 = H2_RPTR(s->a[1]); \
        float32x4_t const *a2 = H2_RPTR(s->a[2]); \
        float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0]; \
        float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL; \
        if (__builtin_expect(d1 == NULL, 1)) { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1)); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; \
            } \
        } else { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1)); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; d1[g] = sum; \
            } \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DPH_CONST_B: { \
        float32x4_t cv = vld1q_f32(port_program_constant(s->const_index)); \
        if (s->neg_mask & 2) cv = h2_neg4(cv); \
        float32x4_t const cw3 = vdupq_laneq_f32(cv, 3); \
        float32x4_t const *a0 = H2_RPTR(s->a[0]); \
        float32x4_t const *a1 = H2_RPTR(s->a[1]); \
        float32x4_t const *a2 = H2_RPTR(s->a[2]); \
        float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0]; \
        float32x4_t *d1 = (s->dst_row1 != 0xFF) ? (float32x4_t *)rows[s->dst_row1] : NULL; \
        if (__builtin_expect(d1 == NULL, 1)) { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t sum = vaddq_f32(vaddq_f32(p2, vaddq_f32(p0, p1)), cw3); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; \
            } \
        } else { \
            for (int g = 0; g < groups; g++) { \
                float32x4_t p0 = vmulq_laneq_f32(a0[g], cv, 0); \
                float32x4_t p1 = vmulq_laneq_f32(a1[g], cv, 1); \
                float32x4_t p2 = vmulq_laneq_f32(a2[g], cv, 2); \
                float32x4_t sum = vaddq_f32(vaddq_f32(p2, vaddq_f32(p0, p1)), cw3); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; d1[g] = sum; \
            } \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT3_REG: { \
        float32x4_t const *a0 = H2_RPTR(s->a[0]); \
        float32x4_t const *a1 = H2_RPTR(s->a[1]); \
        float32x4_t const *a2 = H2_RPTR(s->a[2]); \
        float32x4_t const *b0 = H2_RPTR(s->b[0]); \
        float32x4_t const *b1 = H2_RPTR(s->b[1]); \
        float32x4_t const *b2 = H2_RPTR(s->b[2]); \
        if (__builtin_expect(s->dst_row0 != 0xFF && s->dst_row1 == 0xFF, 1)) { \
            float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t sum = vaddq_f32(vmulq_f32(a2[g], b2[g]), \
                                            vaddq_f32(vmulq_f32(a0[g], b0[g]), vmulq_f32(a1[g], b1[g]))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; \
            } \
        } else { \
            float32x4_t sums[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t sum = vaddq_f32(vmulq_f32(a2[g], b2[g]), \
                                            vaddq_f32(vmulq_f32(a0[g], b0[g]), vmulq_f32(a1[g], b1[g]))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                sums[g] = sum; \
            } \
            H2_PARTS(s->vparts) h2_store_row(rows, s, i, groups, sums); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT4_REG: { \
        float32x4_t const *a0 = H2_RPTR(s->a[0]); \
        float32x4_t const *a1 = H2_RPTR(s->a[1]); \
        float32x4_t const *a2 = H2_RPTR(s->a[2]); \
        float32x4_t const *a3 = H2_RPTR(s->a[3]); \
        float32x4_t const *b0 = H2_RPTR(s->b[0]); \
        float32x4_t const *b1 = H2_RPTR(s->b[1]); \
        float32x4_t const *b2 = H2_RPTR(s->b[2]); \
        float32x4_t const *b3 = H2_RPTR(s->b[3]); \
        if (__builtin_expect(s->dst_row0 != 0xFF && s->dst_row1 == 0xFF, 1)) { \
            float32x4_t *d0 = (float32x4_t *)rows[s->dst_row0]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t sum = vaddq_f32(vmulq_f32(a3[g], b3[g]), \
                                            vaddq_f32(vmulq_f32(a2[g], b2[g]), \
                                                      vaddq_f32(vmulq_f32(a0[g], b0[g]), vmulq_f32(a1[g], b1[g])))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                d0[g] = sum; \
            } \
        } else { \
            float32x4_t sums[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t sum = vaddq_f32(vmulq_f32(a3[g], b3[g]), \
                                            vaddq_f32(vmulq_f32(a2[g], b2[g]), \
                                                      vaddq_f32(vmulq_f32(a0[g], b0[g]), vmulq_f32(a1[g], b1[g])))); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
                sums[g] = sum; \
            } \
            H2_PARTS(s->vparts) h2_store_row(rows, s, i, groups, sums); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT_IDX_B: \
        nan_ok[0] = h2_step_dot_idx_b(rows, groups, s, nan_ok[0]); \
        s++; goto *jt[s->op]; \
 \
    L_INDEXED_FAST: \
        nan_ok[0] = h2_step_indexed_fast(rows, groups, s, nan_ok[0]); \
        s++; goto *jt[s->op]; \
 \
    L_ADDRESS: { \
        float const *cp = (s->const_which & 1) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        float32x4_t ca0 = (s->const_which & 1) ? h2_const_splat(cp, s->a[0], s->neg_mask & 1) : vdupq_n_f32(0.0f); \
        float32x4_t const *pa0 = (s->const_which & 1) ? NULL : H2_RPTR(s->a[0]); \
        for (int g = 0; g < groups; g++) { \
            float32x4_t a = pa0 ? H2_XOR(pa0[g], sa) : ca0; \
            rows[PORT_ROW_ADDRESS][g] = (__m128)a; \
            rows[PORT_ROW_WHOLE][g] = (__m128)vreinterpretq_f32_s32(h2_address_step4(a)); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_DOT_GEN: { \
        float const *cp = (s->const_which & 3) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0); \
        float32x4_t ca[4], cb[4], sums[PORT_PROGRAM_GROUPS]; \
        if (s->const_which & 1) for (int i = 0; i < 4; i++) ca[i] = h2_const_splat(cp, s->a[i], s->neg_mask & 1); \
        if (s->const_which & 2) for (int i = 0; i < 4; i++) cb[i] = h2_const_splat(cp, s->b[i], s->neg_mask & 2); \
        for (int g = 0; g < groups; g++) { \
            float32x4_t a0 = (s->const_which & 1) ? ca[0] : H2_XOR(H2_ROW_AT(s->a[0], g), sa); \
            float32x4_t a1 = (s->const_which & 1) ? ca[1] : H2_XOR(H2_ROW_AT(s->a[1], g), sa); \
            float32x4_t a2 = (s->const_which & 1) ? ca[2] : H2_XOR(H2_ROW_AT(s->a[2], g), sa); \
            float32x4_t b0 = (s->const_which & 2) ? cb[0] : H2_XOR(H2_ROW_AT(s->b[0], g), sb); \
            float32x4_t b1 = (s->const_which & 2) ? cb[1] : H2_XOR(H2_ROW_AT(s->b[1], g), sb); \
            float32x4_t b2 = (s->const_which & 2) ? cb[2] : H2_XOR(H2_ROW_AT(s->b[2], g), sb); \
            float32x4_t sum = vaddq_f32(vmulq_f32(a2, b2), vaddq_f32(vmulq_f32(a0, b0), vmulq_f32(a1, b1))); \
            if (s->op == H2_OP_DOT4) { \
                float32x4_t a3 = (s->const_which & 1) ? ca[3] : H2_XOR(H2_ROW_AT(s->a[3], g), sa); \
                float32x4_t b3 = (s->const_which & 2) ? cb[3] : H2_XOR(H2_ROW_AT(s->b[3], g), sb); \
                sum = vaddq_f32(vmulq_f32(a3, b3), sum); \
            } else if (s->op == H2_OP_DPH) { \
                float32x4_t b3 = (s->const_which & 2) ? cb[3] : H2_XOR(H2_ROW_AT(s->b[3], g), sb); \
                sum = vaddq_f32(sum, b3); \
            } \
            nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(sum, sum)); \
            sums[g] = sum; \
        } \
        H2_PARTS(s->vparts) h2_store_row(rows, s, i, groups, sums); \
        s++; goto *jt[s->op]; \
    } \
 \
    L_MAD_REG: \
        H2_PARTS(s->vparts) { \
            float32x4_t const *pa = H2_RPTR(s->a[i]); \
            float32x4_t const *pb = H2_RPTR(s->b[i]); \
            float32x4_t const *pc = H2_RPTR(s->c[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                r[g] = vaddq_f32(vmulq_f32(pa[g], pb[g]), pc[g]); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
 \
    L_MAD_CONST: { \
        uint8_t const cw = s->const_which; \
        float const *cp = (cw & 7) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0); \
        uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0); \
        H2_PARTS(s->vparts) { \
            float32x4_t ca = (cw & 1) ? h2_const_splat(cp, s->a[i], s->neg_mask & 1) : vdupq_n_f32(0.0f); \
            float32x4_t cb = (cw & 2) ? h2_const_splat(cp, s->b[i], s->neg_mask & 2) : vdupq_n_f32(0.0f); \
            float32x4_t cc = (cw & 4) ? h2_const_splat(cp, s->c[i], s->neg_mask & 4) : vdupq_n_f32(0.0f); \
            float32x4_t const *pa = (cw & 1) ? NULL : H2_RPTR(s->a[i]); \
            float32x4_t const *pb = (cw & 2) ? NULL : H2_RPTR(s->b[i]); \
            float32x4_t const *pc = (cw & 4) ? NULL : H2_RPTR(s->c[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t a = pa ? H2_XOR(pa[g], sa) : ca; \
                float32x4_t b = pb ? H2_XOR(pb[g], sb) : cb; \
                float32x4_t c = pc ? H2_XOR(pc[g], sc) : cc; \
                r[g] = vaddq_f32(vmulq_f32(a, b), c); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_MUL_REG: \
        H2_PARTS(s->vparts) { \
            float32x4_t const *pa = H2_RPTR(s->a[i]); \
            float32x4_t const *pb = H2_RPTR(s->b[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                r[g] = vmulq_f32(pa[g], pb[g]); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
 \
    L_MUL_CONST: { \
        uint8_t const cw = s->const_which; \
        float const *cp = (cw & 3) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        uint32x4_t const sb = (s->neg_mask & 2) ? sign_bit : vdupq_n_u32(0); \
        H2_PARTS(s->vparts) { \
            float32x4_t ca = (cw & 1) ? h2_const_splat(cp, s->a[i], s->neg_mask & 1) : vdupq_n_f32(0.0f); \
            float32x4_t cb = (cw & 2) ? h2_const_splat(cp, s->b[i], s->neg_mask & 2) : vdupq_n_f32(0.0f); \
            float32x4_t const *pa = (cw & 1) ? NULL : H2_RPTR(s->a[i]); \
            float32x4_t const *pb = (cw & 2) ? NULL : H2_RPTR(s->b[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t a = pa ? H2_XOR(pa[g], sa) : ca; \
                float32x4_t b = pb ? H2_XOR(pb[g], sb) : cb; \
                r[g] = vmulq_f32(a, b); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_ADD_REG: \
        H2_PARTS(s->vparts) { \
            float32x4_t const *pa = H2_RPTR(s->a[i]); \
            float32x4_t const *pc = H2_RPTR(s->c[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                r[g] = vaddq_f32(pa[g], pc[g]); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
 \
    L_ADD_CONST: { \
        uint8_t const cw = s->const_which; \
        float const *cp = (cw & 5) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        uint32x4_t const sc = (s->neg_mask & 4) ? sign_bit : vdupq_n_u32(0); \
        H2_PARTS(s->vparts) { \
            float32x4_t ca = (cw & 1) ? h2_const_splat(cp, s->a[i], s->neg_mask & 1) : vdupq_n_f32(0.0f); \
            float32x4_t cc = (cw & 4) ? h2_const_splat(cp, s->c[i], s->neg_mask & 4) : vdupq_n_f32(0.0f); \
            float32x4_t const *pa = (cw & 1) ? NULL : H2_RPTR(s->a[i]); \
            float32x4_t const *pc = (cw & 4) ? NULL : H2_RPTR(s->c[i]); \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            for (int g = 0; g < groups; g++) { \
                float32x4_t a = pa ? H2_XOR(pa[g], sa) : ca; \
                float32x4_t c = pc ? H2_XOR(pc[g], sc) : cc; \
                r[g] = vaddq_f32(a, c); \
                nan_ok[g] = vandq_u32(nan_ok[g], vceqq_f32(r[g], r[g])); \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_MOV_FAST: { \
        uint8_t const cw = s->const_which; \
        float const *cp = (cw & 1) ? port_program_constant(s->const_index) : NULL; \
        uint32x4_t const sa = (s->neg_mask & 1) ? sign_bit : vdupq_n_u32(0); \
        H2_PARTS(s->vparts) { \
            float32x4_t r[PORT_PROGRAM_GROUPS]; \
            if (cw & 1) { \
                float32x4_t ca = h2_const_splat(cp, s->a[i], s->neg_mask & 1); \
                for (int g = 0; g < groups; g++) r[g] = ca; \
            } else { \
                float32x4_t const *pa = H2_RPTR(s->a[i]); \
                if (s->neg_mask & 1) \
                    for (int g = 0; g < groups; g++) r[g] = H2_XOR(pa[g], sa); \
                else \
                    for (int g = 0; g < groups; g++) r[g] = pa[g]; \
            } \
            h2_store_row(rows, s, i, groups, r); \
        } \
        s++; goto *jt[s->op]; \
    } \
 \
    L_COMPARE: \
        h2_step_compare(rows, groups, s); \
        s++; goto *jt[s->op]; \
 \
    L_SCALAR_FAST: \
        h2_step_scalar_fast(rows, groups, s); \
        s++; goto *jt[s->op]; \
 \
    L_GENERIC: \
        nan_ok[0] = h2_step_generic(rows, groups, s, nan_ok[0]); \
        s++; goto *jt[s->op]; \
 \
    L_END:; \
 \
    uint32x4_t combined = nan_ok[0]; \
    for (int g = 1; g < groups; g++) \
        combined = vandq_u32(combined, nan_ok[g]); \
    if (__builtin_expect(vminvq_u32(combined) == 0, 0)) { \
        h2_vcode_again++; \
        return 0; \
    } \
    h2_vcode_runs++; \
    return 1; \
}

H2_DEFINE_RUNNER(h2_rows_run_4, (port_row * __restrict rows), PORT_PROGRAM_GROUPS)
H2_DEFINE_RUNNER(h2_rows_run_1, (port_row * __restrict rows), 1)
H2_DEFINE_RUNNER(h2_rows_run_short, (port_row * __restrict rows, int n_groups), n_groups)

int port_row_code_run(port_row rows[PORT_ROWS], int groups)
{
    if (__builtin_expect(groups == PORT_PROGRAM_GROUPS, 1))
        return h2_rows_run_4(rows);
    if (__builtin_expect(groups == 1, 1))
        return h2_rows_run_1(rows);
    return h2_rows_run_short(rows, groups);
}
