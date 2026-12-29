// NV12 render pass. Decoded pictures may still be reference pictures, so
// edited frames use a separate pool; clean frames never enter this path.
#include <arm_neon.h>
#include "match.inc"
#include <time.h>
#include <VideoToolbox/VTPixelTransferSession.h>
static VTPixelTransferSessionRef converter;
static CFDictionaryRef pool_ceiling;
static int drain_encoder(void);
static void mirror(const uint8_t *s,uint8_t *d,int width,int uv){
    int x=0;
    for(;x+16<=width;x+=16){
        uint8x16_t v=vld1q_u8(s+width-x-16);
        if(uv) v=vreinterpretq_u8_u16(vrev64q_u16(vreinterpretq_u16_u8(v)));
        else v=vrev64q_u8(v);
        vst1q_u8(d+x,vextq_u8(v,v,8));
    }
    if(uv) for(;x<width;x+=2){d[x]=s[width-x-2];d[x+1]=s[width-x-1];}
    else for(;x<width;x++)d[x]=s[width-1-x];
}
static void release_rendered(void *opaque,uint8_t *data){
    (void) opaque; CVPixelBufferRelease((CVPixelBufferRef)data);
}
static int render_nv12(CVPixelBufferRef src,CVPixelBufferRef dst,int w,int h,uint32_t fmt,int effect){
    if(CVPixelBufferLockBaseAddress(src,kCVPixelBufferLock_ReadOnly)) {
        CVPixelBufferRelease(dst);return -1;
    }
    if(CVPixelBufferLockBaseAddress(dst,0)) {
        CVPixelBufferUnlockBaseAddress(src,kCVPixelBufferLock_ReadOnly);
        CVPixelBufferRelease(dst);return -1;
    }
    if(effect==MATCH_SURFACE)match_frame(src,dst,w,h);
    else for(int uv=0;uv<=1;uv++){
        size_t ss=CVPixelBufferGetBytesPerRowOfPlane(src,uv),ds=CVPixelBufferGetBytesPerRowOfPlane(dst,uv);
        const uint8_t *s=CVPixelBufferGetBaseAddressOfPlane(src,uv);
        uint8_t *d=CVPixelBufferGetBaseAddressOfPlane(dst,uv);
        int lines=h>>uv,bar=(h/8 & ~1)>>uv;
        // Apply a half turn in a single pass. Reverse whole chroma pairs
        // and keep the UV order within each pair, including the row tail.
        const uint8_t *base=s;
        int reverse_y=effect==4 || effect==5;
        int reverse_x=effect==2 || effect==5;
        for(int y=0;y<lines;y++,d+=ds) {
            s=base+(size_t)(reverse_y?lines-1-y:y)*ss;
            if(effect==1 && uv)memset(d,128,w);
            else if(reverse_x)mirror(s,d,w,uv);
            else if(effect==3 && (y<bar || y>=lines-bar))
                memset(d,uv?128:fmt==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange?16:0,w);
            else memcpy(d,s,w);
        }
    }
    CVPixelBufferUnlockBaseAddress(dst,0);
    CVPixelBufferUnlockBaseAddress(src,kCVPixelBufferLock_ReadOnly);
    CVBufferPropagateAttachments(src,dst);
    return 0;
}
static int render_frame(int effect) {
    CVPixelBufferRef src=(CVPixelBufferRef)picture->data[3],dst=NULL;
    int w=picture->width,h=picture->height;
    uint32_t fmt=effect<0?kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:CVPixelBufferGetPixelFormatType(src);
    if(effect<0 && !converter){
        REQUIRE(VTPixelTransferSessionCreate(NULL,&converter)==noErr && converter,
                "No VideoToolbox pixel transfer session.");
    }
    if(!pool){
        const void *keys[]={kCVPixelBufferWidthKey,kCVPixelBufferHeightKey,
            kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferIOSurfacePropertiesKey};
        const void *values[]={CFNumberCreate(NULL,kCFNumberIntType,&w),CFNumberCreate(NULL,kCFNumberIntType,&h),
            CFNumberCreate(NULL,kCFNumberIntType,&fmt),CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks)};
        CFDictionaryRef attrs=CFDictionaryCreate(NULL,keys,values,4,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        CVReturn code=CVPixelBufferPoolCreate(NULL,NULL,attrs,&pool);
        for(int i=0;i<4;i++)CFRelease(values[i]);
        CFRelease(attrs);
        REQUIRE(!code,"Unable to allocate render pool.");
        // Frame reordering requires the codec to retain several surfaces.
        // The cap stays independent of the sequence and clip count.
        int limit=match_preset?14:3;
        const void *key=kCVPixelBufferPoolAllocationThresholdKey;
        const void *value=CFNumberCreate(NULL,kCFNumberIntType,&limit);
        pool_ceiling=CFDictionaryCreate(NULL,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        CFRelease(value);
        REQUIRE(pool_ceiling,"No memory for the render threshold.");
    }
    // The compressor retains CVPixelBuffers asynchronously. Bound the pool,
    // wait for completion and service output while the media engine is busy.
    uint64_t deadline=clock_gettime_nsec_np(CLOCK_MONOTONIC)+3000000000ULL;
    while(!interrupted) {
        CVReturn code=CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL,pool,pool_ceiling,&dst);
        if(!code && dst)break;
        REQUIRE(code==kCVReturnWouldExceedAllocationThreshold &&
                clock_gettime_nsec_np(CLOCK_MONOTONIC)<deadline,"Waiting for a free render surface failed.");
        CHECK(drain_encoder());
        struct timespec pause={0,500000};
        nanosleep(&pause,NULL);
    }
    REQUIRE(dst,"Cancelled.");
    if(effect<0){
        // The original 10-bit ProRes surface remains a decoder reference.
        // Convert to the compressor's limited-range NV12 pool on the device.
        CVBufferRemoveAllAttachments(dst);
        CVBufferPropagateAttachments(src,dst);
        OSStatus status=VTPixelTransferSessionTransferImage(converter,src,dst);
        if(status!=noErr){
            CVPixelBufferRelease(dst);
            fprintf(stderr,"ProRes 422 conversion failed (%d).\n",(int)status);
            return -1;
        }
        goto complete;
    }
    if(render_nv12(src,dst,w,h,fmt,effect)<0)return -1;
complete:
    av_buffer_unref(&picture->buf[0]);
    picture->data[3]=(uint8_t *)dst;
    picture->buf[0]=av_buffer_create((uint8_t *)dst,1,release_rendered,NULL,0);
    if(!picture->buf[0]){CVPixelBufferRelease(dst);return -1;}
    return 0;
}
