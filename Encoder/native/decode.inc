// Direct VideoToolbox input. Callers receive pictures in submission order. Each
// submission has its own slot, so callback order cannot change the timeline.
// In-flight decompressions are bounded. The output backpressure semaphore
// is released by the compressor's AVBuffer completion, including on failure.
#include <VideoToolbox/VideoToolbox.h>
#include <CoreMedia/CoreMedia.h>
#include <dispatch/dispatch.h>
enum { SLOTS=4, OUTPUT_WINDOW=8 };
typedef struct {
    CVPixelBufferRef pixels;
    int64_t pts;
    OSStatus status;
    dispatch_semaphore_t ready;
} Slot;
typedef struct {
    VTDecompressionSessionRef session;
    CMVideoFormatDescriptionRef format;
    Slot slot[SLOTS];
    dispatch_semaphore_t space;
    int first, count, flushing, delay;
} FastState;
static FastState fast;
static void decoded(void *opaque,void *addr,OSStatus status,VTDecodeInfoFlags flags,
                    CVImageBufferRef image,CMTime pts,CMTime duration) {
    (void)opaque;(void)flags;(void)pts;(void)duration;
    Slot *slot=addr;
    slot->pixels=image?CVPixelBufferRetain(image):NULL;
    slot->status=status;
    dispatch_semaphore_signal(slot->ready);
}
static void release_picture(void *opaque, uint8_t *data) {
    CVPixelBufferRelease((CVPixelBufferRef)data);
    dispatch_semaphore_signal((dispatch_semaphore_t)opaque);
}
static void close_fast_state(FastState *state){
    if(state->session){
        VTDecompressionSessionWaitForAsynchronousFrames(state->session);
        VTDecompressionSessionInvalidate(state->session);
        CFRelease(state->session);
    }
    if(state->format)CFRelease(state->format);
    for(int j=0;j<SLOTS;j++){
        if(state->slot[j].pixels)CVPixelBufferRelease(state->slot[j].pixels);
        if(state->slot[j].ready)dispatch_release(state->slot[j].ready);
    }
    if(state->space)dispatch_release(state->space);
    memset(state,0,sizeof(*state));
}
static int create_fast_state(FastState *state,const AVCodecParameters *p) {
    OSStatus rc;
    if(p->codec_id==AV_CODEC_ID_PRORES){
        CMVideoCodecType type;
        switch(p->codec_tag){
            case MKTAG('a','p','c','o'):type=kCMVideoCodecType_AppleProRes422Proxy;break;
            case MKTAG('a','p','c','s'):type=kCMVideoCodecType_AppleProRes422LT;break;
            case MKTAG('a','p','c','n'):type=kCMVideoCodecType_AppleProRes422;break;
            case MKTAG('a','p','c','h'):type=kCMVideoCodecType_AppleProRes422HQ;break;
            default:return 0;
        }
        rc=CMVideoFormatDescriptionCreate(NULL,type,p->width,p->height,NULL,&state->format);
    }else{
        const int hevc=p->codec_id==AV_CODEC_ID_HEVC;
        if((!hevc && p->codec_id!=AV_CODEC_ID_H264) || p->video_delay<0 || p->video_delay>4 || !p->extradata ||
           p->extradata_size<(hevc?23:7) || p->extradata[0]!=1 || p->format!=AV_PIX_FMT_YUV420P ||
           p->color_range==AVCOL_RANGE_JPEG || (p->width%2) || (p->height%2))return 0;
        CFDataRef data=CFDataCreate(NULL,p->extradata,p->extradata_size);
        const void *ak[]={hevc?CFSTR("hvcC"):CFSTR("avcC")}, *av[]={data};
        CFDictionaryRef atoms=CFDictionaryCreate(NULL,ak,av,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        const void *ek[]={kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms}, *ev[]={atoms};
        CFDictionaryRef ext=CFDictionaryCreate(NULL,ek,ev,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        rc=CMVideoFormatDescriptionCreate(NULL,hevc?kCMVideoCodecType_HEVC:kCMVideoCodecType_H264,p->width,p->height,ext,&state->format);
        CFRelease(ext);CFRelease(atoms);CFRelease(data);
    }
    if(rc)return 0;
    int32_t pix=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef fmt=CFNumberCreate(NULL,kCFNumberSInt32Type,&pix);
    CFDictionaryRef io=CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const void *keys[]={kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[]={fmt,io};
    CFDictionaryRef attrs=CFDictionaryCreate(NULL,keys,values,2,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const void *dk[]={kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder}, *dv[]={kCFBooleanTrue};
    CFDictionaryRef spec=CFDictionaryCreate(NULL,dk,dv,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    VTDecompressionOutputCallbackRecord cb={decoded,NULL};
    rc=VTDecompressionSessionCreate(NULL,state->format,spec,attrs,&cb,&state->session);
    CFRelease(spec);CFRelease(attrs);CFRelease(fmt);CFRelease(io);
    if(rc){close_fast_state(state);return 0;}
    state->delay=p->video_delay;
    state->space=dispatch_semaphore_create(OUTPUT_WINDOW+state->delay);
    for(int j=0;j<SLOTS;j++)state->slot[j].ready=dispatch_semaphore_create(0);
    return 1;
}
static void release_compressed(void *ref,void *data,size_t n){
    (void)data;(void)n;
    AVBufferRef *buffer=ref;
    av_buffer_unref(&buffer);
}
static int submit_fast(FastState *state,AVPacket *input,AVRational tc,int flush){
    state->flushing=flush;
    if(flush) {
        OSStatus rc=VTDecompressionSessionWaitForAsynchronousFrames(state->session);
        REQUIRE(!rc,"Hardware decoder failed to finish.");
        return 0;
    }
    REQUIRE(state->count<SLOTS && (state->delay || input->dts==input->pts),
            "Unexpected frame reordering. Run in quality mode.");
    Slot *slot=&state->slot[(state->first+state->count)%SLOTS];
    slot->pts=av_rescale_q(input->pts,tc,period);
    size_t length=input->size;
    CMBlockBufferRef block=NULL;
    CMSampleBufferRef sample=NULL;
    OSStatus rc;
    // Keep the original AVPacket buffer alive until CoreMedia releases
    // the compressed sample, independent of asynchronous callback order.
    if(input->buf && state!=&fast){
        AVBufferRef *ref=av_buffer_ref(input->buf);
        REQUIRE(ref,"Cannot retain compressed video.");
        CMBlockBufferCustomBlockSource owner={kCMBlockBufferCustomBlockSourceVersion,NULL,release_compressed,ref};
        rc=CMBlockBufferCreateWithMemoryBlock(NULL,input->data,length,NULL,&owner,0,length,0,&block);
        if(rc)av_buffer_unref(&ref);
    }else{
        rc=CMBlockBufferCreateWithMemoryBlock(NULL,NULL,length,NULL,NULL,0,length,0,&block);
        if(!rc)rc=CMBlockBufferReplaceDataBytes(input->data,block,0,length);
    }
    CMSampleTimingInfo timing={CMTimeMake(period.num,period.den),
            CMTimeMake(slot->pts*period.num,period.den),
            state->delay?CMTimeMake(av_rescale_q(input->dts,tc,period)*period.num,period.den):kCMTimeInvalid};
    if(!rc)rc=CMSampleBufferCreateReady(NULL,block,state->format,1,1,&timing,1,&length,&sample);
    if(!rc)rc=VTDecompressionSessionDecodeFrame(state->session,sample,
                            kVTDecodeFrame_EnableAsynchronousDecompression,slot,NULL);
    if(sample)CFRelease(sample);
    if(block)CFRelease(block);
    if(rc){fprintf(stderr,"VideoToolbox decode error %d.\n",(int)rc);return -1;}
    state->count++;
    return 0;
}
static int receive_fast(FastState *state,AVFrame *picture,AVRational tc){
    if(!state->count || (!state->flushing && state->count<SLOTS))return 0;
    Slot *slot=&state->slot[state->first];
    REQUIRE(!dispatch_semaphore_wait(slot->ready,dispatch_time(DISPATCH_TIME_NOW,30LL*NSEC_PER_SEC)),"Decoder stalled.");
    REQUIRE(!slot->status && slot->pixels,"Decoder failed to return a picture.");
    REQUIRE(!dispatch_semaphore_wait(state->space,dispatch_time(DISPATCH_TIME_NOW,30LL*NSEC_PER_SEC)),"Encoder stalled.");
    picture->format=AV_PIX_FMT_VIDEOTOOLBOX;
    picture->width=(int)CVPixelBufferGetWidth(slot->pixels);
    picture->height=(int)CVPixelBufferGetHeight(slot->pixels);
    picture->data[3]=(uint8_t *)slot->pixels;
    picture->buf[0]=av_buffer_create(picture->data[3],1,release_picture,state->space,AV_BUFFER_FLAG_READONLY);
    REQUIRE(picture->buf[0],"Cannot retain hardware buffer.");
    picture->pts=av_rescale_q(slot->pts,period,tc);
    slot->pixels=NULL;
    state->first=(state->first+1)%SLOTS;
    state->count--;
    return 1;
}

static int fast_open(const AVCodecParameters *p){
    return p->codec_id==AV_CODEC_ID_H264 && !p->video_delay && !(p->width%16) && !(p->height%16) && create_fast_state(&fast,p);
}
static void fast_close(void){close_fast_state(&fast);}
static int fast_send(int flush){return submit_fast(&fast,input,video->time_base,flush);}
static int fast_receive(void){return receive_fast(&fast,picture,video->time_base);}
