#include "../apple/PlaneDelta.h"
#include <stdio.h>
#include <assert.h>
static uint8_t a[200100], b[200100];
int main(void) {
    size_t sizes[]={0,1,2,15,16,17,31,32,33,66,428,1920,3840,4096,8192,16383,16384,16385,32775,49002};
    uint32_t seed=72;
    for (unsigned i=0;i<sizeof a;i++) {
        seed=seed*1664525+1013904223;
        a[i]=(uint8_t)(seed>>20);
        b[i]=(uint8_t)(seed>>16);
    }
    for (size_t round=0;round<3;round++) {
        if (round==1) { memset(a,0,sizeof a);memset(b,255,sizeof b); }
        if (round==2) memset(b,0,sizeof b);
        for (size_t k=0;k<sizeof sizes/sizeof sizes[0];k++) {
            size_t w=sizes[k], s=w+5,t=w+31;
            for (size_t start=0;start<16;start++) {
                const uint8_t *x=a+start,*y=b+15-start;
                BloodPlaneDelta d=blood_plane_delta(x,s,y,t,w,4);
                int64_t changes=0,squares=0,peak=0;
                for (size_t j=0;j<4;j++) for (size_t p=0;p<w;p++) {
                    int q=(int)x[j*s+p]-(int)y[j*t+p];
                    if (q<0) q=-q;
                    if (q>peak) peak=q;
                    changes+=!!q;squares+=q*q;
                }
                assert(changes==d.changed && squares==d.squared && peak==d.maximum);
            }
        }
    }
    puts("960 padded and unaligned plane checks passed.");
}
