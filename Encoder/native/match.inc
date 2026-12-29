// 8-bit 4:2:0 Rec.709. Work in a two-row tile and retain no full RGB frame.
// Each lane holds one chroma cell and the four luma values at that cell.
// The two modes use different sample locations and composition precision.
#include <dispatch/dispatch.h>
#include <math.h>
// 1 models an 8-bit After Effects comp. 2 uses Premiere's float range.
static int match_preset;
#include "match_kernel.h"
static inline void match_lines(const MatchFrame *p,int k,int ae){
    match_pair_rows(p,k,ae,p->y+(size_t)(2*k)*p->dy,p->c+(size_t)k*p->du);
}
static void match_band(void *ctx,size_t band){
    const MatchFrame *p=ctx;
    int start=(int)band*8,stop=FFMIN(start+8,p->h/2);
    for(int k=start;k<stop;++k){
        if(p->mode==MATCH_AE)match_lines(p,k,1);
        else match_lines(p,k,0);
    }
}
#ifndef BLOOD_MATCH_KERNEL_TEST
static void match_frame(CVPixelBufferRef src,CVPixelBufferRef dst,int w,int h){
    MatchFrame s={CVPixelBufferGetBaseAddressOfPlane(src,0),CVPixelBufferGetBaseAddressOfPlane(src,1),
        CVPixelBufferGetBaseAddressOfPlane(dst,0),CVPixelBufferGetBaseAddressOfPlane(dst,1),
        CVPixelBufferGetBytesPerRowOfPlane(src,0),CVPixelBufferGetBytesPerRowOfPlane(src,1),
        CVPixelBufferGetBytesPerRowOfPlane(dst,0),CVPixelBufferGetBytesPerRowOfPlane(dst,1),w,h,match_preset};
    dispatch_apply_f((h+15)/16,dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),&s,match_band);
}
#endif
