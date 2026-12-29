/* SPDX-License-Identifier: GPL-2.0-or-later
 * Blood Encoder, 2026. Collect 4x4 CAVLC runs in two vector lookups.
 * The 15-coefficient variant excludes DC and never reads before its input.
 * Only populated entries of the returned level array carry values.
 */
#include <arm_neon.h>
static const uint8_t blood_select[256][16] __attribute__((aligned(64))) = {
#include "blood_select.h"
};
static inline int blood_levels(dctcoef *p, x264_run_level_t *r, unsigned len)
{
    const uint8x8_t weights = {1,2,4,8,16,32,64,128};
    uint16x8_t first = vreinterpretq_u16_s16(vld1q_s16(p));
    uint16x8_t last = vreinterpretq_u16_s16(vld1q_s16(p+len-8));
    unsigned lo = vaddv_u8(vand_u8(vmovn_u16(vtstq_u16(first,first)),weights));
    unsigned hi = vaddv_u8(vand_u8(vmovn_u16(vtstq_u16(last,last)),weights));
    if (len==15) hi &= 254; /* p[7] is in the first vector. */
    unsigned bits = lo | (hi << (len-8));
    int n = __builtin_popcount(hi);
    r->mask = bits;
    r->last = bits ? 31-__builtin_clz(bits) : -1;
    uint8x16_t upper = vqtbl1q_u8(vreinterpretq_u8_u16(last), vld1q_u8(blood_select[hi]));
    uint8x16_t lower = vqtbl1q_u8(vreinterpretq_u8_u16(first), vld1q_u8(blood_select[lo]));
    /* The second store overwrites only unused lanes of the first. */
    vst1q_s16(r->level, vreinterpretq_s16_u8(upper));
    vst1q_s16(r->level+n, vreinterpretq_s16_u8(lower));
    return n+__builtin_popcount(lo);
}
static int blood_level15(dctcoef *p,x264_run_level_t *r){return blood_levels(p,r,15);}
static int blood_level16(dctcoef *p,x264_run_level_t *r){return blood_levels(p,r,16);}
