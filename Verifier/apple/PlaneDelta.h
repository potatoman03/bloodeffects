#ifndef BLOOD_PLANE_DELTA_H
#define BLOOD_PLANE_DELTA_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <arm_neon.h>
typedef struct { int64_t changed, squared, maximum; } BloodPlaneDelta;

// Only count active bytes. Row padding may contain unrelated data.
// Bound 32-bit accumulators to 16,384 samples before reducing to 64 bits.
static inline BloodPlaneDelta blood_plane_delta(const unsigned char *a, size_t sa,
                                               const unsigned char *b, size_t sb,
                                               size_t width, size_t height) {
    BloodPlaneDelta out = {0,0,0};
    uint8x16_t high=vdupq_n_u8(0);
    for (size_t row=0;row<height;row++) {
        const uint8_t *x=a+row*sa,*y=b+row*sb;
        if (memcmp(x,y,width)==0) continue;
        size_t i=0;
        while (width-i>=16) {
            size_t limit = ((width-i)>16384 ? 16384 : width-i) & ~(size_t)15;
            uint32x4_t sum=vdupq_n_u32(0), count=vdupq_n_u32(0);
            for (size_t end=i+limit;i<end;i+=16) {
                uint8x16_t gap=vabdq_u8(vld1q_u8(x+i),vld1q_u8(y+i));
                high=vmaxq_u8(high,gap);
                const uint8x16_t ones=vdupq_n_u8(1);
                uint8x16_t nonzero=vminq_u8(gap,ones);
#if defined(__ARM_FEATURE_DOTPROD)
                count=vdotq_u32(count,nonzero,ones);
                sum=vdotq_u32(sum,gap,gap);
#else
                count=vpadalq_u16(count,vpaddlq_u8(nonzero));
                uint8x8_t low=vget_low_u8(gap);
                sum=vpadalq_u16(sum,vmull_u8(low,low));
                sum=vpadalq_u16(sum,vmull_high_u8(gap,gap));
#endif
            }
            out.squared += (int64_t)vaddlvq_u32(sum);
            out.changed += (int64_t)vaddlvq_u32(count);
        }
        for (;i<width;i++) {
            int v=(int)x[i]-(int)y[i];
            if (v<0) v=-v;
            out.changed += (v!=0);
            out.squared += v*v;
            if (out.maximum<v) out.maximum=v;
        }
    }
    int maxVector=vmaxvq_u8(high);
    if (out.maximum<maxVector) out.maximum=maxVector;
    return out;
}
#endif
