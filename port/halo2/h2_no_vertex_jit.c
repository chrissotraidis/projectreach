/*
 * port/halo2/h2_no_vertex_jit.c: Apple zero-JIT, bit-exact batched-NaN NEON
 * replacement for upstream port/graphics/graphics_program_code.c.
 *
 * Guarantees:
 *   1. ZERO runtime code generation, ZERO W->X transitions, ZERO PROT_EXEC
 *      pages — 100% AOT-compiled ARM64 NEON C code compatible with iOS, iPadOS,
 *      and Mac Catalyst (H9).
 *   2. 100% bit-for-bit identical output to upstream port_rows_loops:
 *      - Compiled with -ffp-contract=off (no FMA rounding differences).
 *      - Speculatively runs all vector mul/add/mad/dot ops using raw NEON
 *        vmulq_f32 / vaddq_f32 with zero per-op FP->GPR stalls, accumulating a
 *        single NEON mask `nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r))`.
 *      - Because IEEE-754 propagates any NaN (including 0*Inf and 0*NaN) through
 *        subsequent additions, checking `vminvq_u32(nan_ok) == 0` ONCE at the
 *        end of the entire block catches every NaN edge case and returns 0 so
 *        graphics_program_rows.c transparently reruns that block through exact
 *        port_rows_begin + port_rows_loops.
 *      - Supports HALO2_PORT_VERTEX_CODE=check (bit-exact comparison against
 *        port_rows_loops on every vertex block) and HALO2_PORT_VERTEX_CODE=0.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <math.h>
#include <stddef.h>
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

int port_row_code_find(void)
{
    port_program_plan_rows();
    h2_vcode_plans++;
    return 1;
}

/* ---- pure-NEON, zero-stall row evaluator ---- */

#define H2_INLINE static inline __attribute__((always_inline))
#define H2_ROW_AT(place) (*(float32x4_t const *)((char const *)rows + (place) + (int)sizeof(__m128) * g))
#define H2_XOR(v, s) vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), (s)))
#define H2_A(i) H2_XOR(H2_ROW_AT(s->a[i]), sa)
#define H2_B(i) H2_XOR(H2_ROW_AT(s->b[i]), sb)
#define H2_C(i) H2_XOR(H2_ROW_AT(s->c[i]), sc)
#define H2_PARTS(mask) for (int i = 0; i < 4; i++) if ((mask) & (8u >> i))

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

H2_INLINE void h2_rows_init(port_row *rows, int groups)
{
    float32x4_t const zero = vdupq_n_f32(0.0f);
    float32x4_t const one = vdupq_n_f32(1.0f);
    for (int g = 0; g < groups; g++) {
        rows[PORT_ROW_ADDRESS][g] = (__m128)zero;
        rows[PORT_ROW_WHOLE][g] = (__m128)zero;
        rows[PORT_ROW_ZERO + 0][g] = (__m128)zero;
        rows[PORT_ROW_ZERO + 1][g] = (__m128)zero;
        rows[PORT_ROW_ZERO + 2][g] = (__m128)zero;
        rows[PORT_ROW_ZERO + 3][g] = (__m128)zero;
    }
    int const zc = port_row_shape.zero_count;
    for (int i = 0; i < zc; i++) {
        unsigned char const r = port_row_shape.zeros[i];
        for (int g = 0; g < groups; g++)
            rows[r][g] = (__m128)zero;
    }
    int const oc = port_row_shape.one_count;
    for (int i = 0; i < oc; i++) {
        unsigned char const r = port_row_shape.ones[i];
        for (int g = 0; g < groups; g++)
            rows[r][g] = (__m128)one;
    }
}

H2_INLINE int h2_rows_run_fast(port_row * __restrict rows, int const groups)
{
    h2_rows_init(rows, groups);

    DWORD const steps = port_program_blocks.steps;
    uint32x4_t nan_ok = vdupq_n_u32(0xFFFFFFFFu);
    float32x4_t const one = vdupq_n_f32(1.0f);
    float32x4_t const zero = vdupq_n_f32(0.0f);
    uint32x4_t const one_bits = vreinterpretq_u32_f32(one);

    for (DWORD n = 0; n < steps; n++) {
        struct port_row_step const * __restrict s = &port_row_steps[n];
        port_row vector[4], scalar[4];

        if (__builtin_expect(s->position != 0, 0)) {
            for (int i = 0; i < 4; i++)
                for (int g = 0; g < groups; g++)
                    rows[PORT_ROW_POSITION + i][g] = rows[PORT_ROW_OUTPUT + i][g];
        }

        if (s->constant == 1) {
            float const *c = port_program_constant(s->constant_index);
            float32x4_t c0 = vdupq_n_f32(c[0]);
            float32x4_t c1 = vdupq_n_f32(c[1]);
            float32x4_t c2 = vdupq_n_f32(c[2]);
            float32x4_t c3 = vdupq_n_f32(c[3]);
            for (int g = 0; g < groups; g++) {
                rows[PORT_ROW_CONSTANT + 0][g] = (__m128)c0;
                rows[PORT_ROW_CONSTANT + 1][g] = (__m128)c1;
                rows[PORT_ROW_CONSTANT + 2][g] = (__m128)c2;
                rows[PORT_ROW_CONSTANT + 3][g] = (__m128)c3;
            }
        } else if (__builtin_expect(s->constant == 2, 0)) {
            for (int g = 0; g < groups; g++) {
                float address[4];
                float const *lane[4];
                vst1q_f32(address, (float32x4_t)rows[PORT_ROW_ADDRESS][g]);
                for (int l = 0; l < 4; l++)
                    lane[l] = port_program_constant(s->constant_index + port_address_step(address[l]));
                h2_rows_from_lanes(rows + PORT_ROW_CONSTANT, g, lane[0], lane[1], lane[2], lane[3]);
            }
        }

        unsigned const vop = s->vector_op;
        unsigned const vparts = s->vector_parts;
        if (vop != PORT_VECTOR_NONE) {
            uint32x4_t const sa = vreinterpretq_u32_f32((float32x4_t)s->sign[0]);
            uint32x4_t const sb = vreinterpretq_u32_f32((float32x4_t)s->sign[1]);
            uint32x4_t const sc = vreinterpretq_u32_f32((float32x4_t)s->sign[2]);

            switch (vop) {
            case PORT_VECTOR_DOT3:
                if (vparts) {
                    float32x4_t sums[PORT_PROGRAM_GROUPS];
                    for (int g = 0; g < groups; g++) {
                        float32x4_t p0 = vmulq_f32(H2_A(0), H2_B(0));
                        float32x4_t p1 = vmulq_f32(H2_A(1), H2_B(1));
                        float32x4_t p2 = vmulq_f32(H2_A(2), H2_B(2));
                        float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                        sums[g] = sum;
                    }
                    if (!s->scalar_parts && !s->position_back) {
                        H2_PARTS(s->vector_mask)
                            for (int g = 0; g < groups; g++)
                                rows[s->vector_row + i][g] = (__m128)sums[g];
                        if (s->output_mask && !s->output_from_scalar) {
                            H2_PARTS(s->output_mask)
                                for (int g = 0; g < groups; g++)
                                    rows[s->output_row + i][g] = (__m128)sums[g];
                        }
                        continue;
                    }
                    H2_PARTS(vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)sums[g];
                }
                break;

            case PORT_VECTOR_DOT_POINT:
                if (vparts) {
                    float32x4_t sums[PORT_PROGRAM_GROUPS];
                    for (int g = 0; g < groups; g++) {
                        float32x4_t p0 = vmulq_f32(H2_A(0), H2_B(0));
                        float32x4_t p1 = vmulq_f32(H2_A(1), H2_B(1));
                        float32x4_t p2 = vmulq_f32(H2_A(2), H2_B(2));
                        float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1));
                        sum = vaddq_f32(sum, H2_B(3));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                        sums[g] = sum;
                    }
                    if (!s->scalar_parts && !s->position_back) {
                        H2_PARTS(s->vector_mask)
                            for (int g = 0; g < groups; g++)
                                rows[s->vector_row + i][g] = (__m128)sums[g];
                        if (s->output_mask && !s->output_from_scalar) {
                            H2_PARTS(s->output_mask)
                                for (int g = 0; g < groups; g++)
                                    rows[s->output_row + i][g] = (__m128)sums[g];
                        }
                        continue;
                    }
                    H2_PARTS(vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)sums[g];
                }
                break;

            case PORT_VECTOR_DOT4:
                if (vparts) {
                    float32x4_t sums[PORT_PROGRAM_GROUPS];
                    for (int g = 0; g < groups; g++) {
                        float32x4_t p0 = vmulq_f32(H2_A(0), H2_B(0));
                        float32x4_t p1 = vmulq_f32(H2_A(1), H2_B(1));
                        float32x4_t p2 = vmulq_f32(H2_A(2), H2_B(2));
                        float32x4_t p3 = vmulq_f32(H2_A(3), H2_B(3));
                        float32x4_t sum = vaddq_f32(p2, vaddq_f32(p0, p1));
                        sum = vaddq_f32(p3, sum);
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(sum, sum));
                        sums[g] = sum;
                    }
                    if (!s->scalar_parts && !s->position_back) {
                        H2_PARTS(s->vector_mask)
                            for (int g = 0; g < groups; g++)
                                rows[s->vector_row + i][g] = (__m128)sums[g];
                        if (s->output_mask && !s->output_from_scalar) {
                            H2_PARTS(s->output_mask)
                                for (int g = 0; g < groups; g++)
                                    rows[s->output_row + i][g] = (__m128)sums[g];
                        }
                        continue;
                    }
                    H2_PARTS(vparts)
                        for (int g = 0; g < groups; g++)
                            vector[i][g] = (__m128)sums[g];
                }
                break;

            case PORT_VECTOR_MULTIPLY_ADD:
                H2_PARTS(vparts) {
                    for (int g = 0; g < groups; g++) {
                        float32x4_t r = vaddq_f32(vmulq_f32(H2_A(i), H2_B(i)), H2_C(i));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                        vector[i][g] = (__m128)r;
                    }
                }
                break;

            case PORT_VECTOR_MULTIPLY:
                H2_PARTS(vparts) {
                    for (int g = 0; g < groups; g++) {
                        float32x4_t r = vmulq_f32(H2_A(i), H2_B(i));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                        vector[i][g] = (__m128)r;
                    }
                }
                break;

            case PORT_VECTOR_ADD:
                H2_PARTS(vparts) {
                    for (int g = 0; g < groups; g++) {
                        float32x4_t r = vaddq_f32(H2_A(i), H2_C(i));
                        nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r));
                        vector[i][g] = (__m128)r;
                    }
                }
                break;

            case PORT_VECTOR_MOVE:
                H2_PARTS(vparts)
                    for (int g = 0; g < groups; g++)
                        vector[i][g] = (__m128)H2_A(i);
                break;

            case PORT_VECTOR_DISTANCE:
                for (int g = 0; g < groups; g++) {
                    float32x4_t r1 = vmulq_f32(H2_A(1), H2_B(1));
                    nan_ok = vandq_u32(nan_ok, vceqq_f32(r1, r1));
                    vector[0][g] = (__m128)one;
                    vector[1][g] = (__m128)r1;
                    vector[2][g] = (__m128)H2_A(2);
                    vector[3][g] = (__m128)H2_B(3);
                }
                break;

            case PORT_VECTOR_LEAST:
                H2_PARTS(vparts)
                    for (int g = 0; g < groups; g++) {
                        float32x4_t a = H2_A(i), b = H2_B(i);
                        vector[i][g] = (__m128)vbslq_f32(vcltq_f32(a, b), a, b);
                    }
                break;

            case PORT_VECTOR_MOST:
                H2_PARTS(vparts)
                    for (int g = 0; g < groups; g++) {
                        float32x4_t a = H2_A(i), b = H2_B(i);
                        vector[i][g] = (__m128)vbslq_f32(vcgeq_f32(a, b), a, b);
                    }
                break;

            case PORT_VECTOR_BELOW:
                H2_PARTS(vparts)
                    for (int g = 0; g < groups; g++) {
                        uint32x4_t m = vcltq_f32(H2_A(i), H2_B(i));
                        vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(m, one_bits));
                    }
                break;

            case PORT_VECTOR_NOT_BELOW:
                H2_PARTS(vparts)
                    for (int g = 0; g < groups; g++) {
                        uint32x4_t m = vcgeq_f32(H2_A(i), H2_B(i));
                        vector[i][g] = (__m128)vreinterpretq_f32_u32(vandq_u32(m, one_bits));
                    }
                break;

            case PORT_VECTOR_ADDRESS:
                for (int g = 0; g < groups; g++) {
                    rows[PORT_ROW_ADDRESS][g] = (__m128)H2_A(0);
                    vector[0][g] = vector[1][g] = vector[2][g] = vector[3][g] = (__m128)zero;
                }
                break;

            default:
                break;
            }
        }

        if (s->scalar_parts) {
            uint32x4_t const sc = vreinterpretq_u32_f32((float32x4_t)s->sign[2]);
            unsigned const sop = s->scalar_op;
            if (sop == PORT_SCALAR_MOVE) {
                for (int g = 0; g < groups; g++)
                    for (int i = 0; i < 4; i++)
                        scalar[i][g] = (__m128)H2_C(i);
            } else if (sop <= PORT_SCALAR_OVER_ROOT) {
                for (int g = 0; g < groups; g++) {
                    float32x4_t const c = H2_C(0);
                    float32x4_t val;
                    if (sop == PORT_SCALAR_OVER)
                        val = vdivq_f32(one, c);
                    else if (sop == PORT_SCALAR_OVER_HELD)
                        val = h2_row_rcc(c);
                    else
                        val = vdivq_f32(one, vsqrtq_f32(vabsq_f32(c)));
                    scalar[0][g] = scalar[1][g] = scalar[2][g] = scalar[3][g] = (__m128)val;
                }
            } else {
                int const exp_only = port_row_exponent_only(sop, s->scalar_parts);
                for (int g = 0; g < groups; g++) {
                    if (exp_only) {
                        __m128 exponent[4];
                        if (port_row_exponent(sop, s->scalar_parts, (__m128)H2_C(0), exponent)) {
                            for (int i = 0; i < 4; i++)
                                scalar[i][g] = exponent[i];
                            continue;
                        }
                    }
                    float parts[4][4], lane[4], result[4][4];
                    for (int i = 0; i < 4; i++)
                        vst1q_f32(parts[i], H2_C(i));
                    for (int l = 0; l < 4; l++) {
                        for (int i = 0; i < 4; i++)
                            lane[i] = parts[i][l];
                        port_program_scalar(sop, lane, result[l]);
                    }
                    h2_rows_from_lanes(scalar, g, result[0], result[1], result[2], result[3]);
                }
            }
        }

        port_row *output = s->output_from_scalar ? scalar : vector;
        if (s->vector_mask) {
            H2_PARTS(s->vector_mask)
                for (int g = 0; g < groups; g++)
                    rows[s->vector_row + i][g] = vector[i][g];
        }
        if (s->scalar_mask) {
            H2_PARTS(s->scalar_mask)
                for (int g = 0; g < groups; g++)
                    rows[s->scalar_row + i][g] = scalar[i][g];
        }
        if (s->output_mask) {
            H2_PARTS(s->output_mask)
                for (int g = 0; g < groups; g++)
                    rows[s->output_row + i][g] = output[i][g];
        }
        if (__builtin_expect(s->position_back != 0, 0)) {
            H2_PARTS(s->position_back)
                for (int g = 0; g < groups; g++)
                    rows[PORT_ROW_OUTPUT + i][g] = rows[PORT_ROW_POSITION + i][g];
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
