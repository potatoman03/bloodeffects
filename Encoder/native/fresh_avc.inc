// Synchronous NV12 input. The image remains locked until all slices
// have finished. Eligible lanes read it directly. Other formats use the
// codec's regular copy. Neither path keeps an input surface after return.
#include <x264.h>
typedef struct {
    x264_t *core;
    uint8_t sps[1024],pps[256];
    int ready;
} FreshAVC;

// Allocate room for worst-case escaping but only the pages actually
// written become resident. FFmpeg receives the actual access-unit length.
static uint8_t *avc_reserve(void *opaque,int capacity){
    AVPacket *p=opaque;
    if(!p || capacity<=0 || capacity>32<<20 || fresh_new_packet(p,capacity)<0)return NULL;
    return p->data;
}
static int avc_start(FreshAVC *avc,SpliceConfig *config,int width,int height,
                     AVRational aspect,int mbps){
    x264_param_t p;
    REQUIRE(!x264_param_default_preset(&p,"ultrafast","zerolatency"),
            "Cannot initialize the AVC preset.");
    p.i_width=width;
    p.i_height=height;
    p.i_csp=X264_CSP_NV12;
    p.i_threads=FFMIN(policy.slices,FFMAX(1,height/64));p.b_sliced_threads=1;
    p.i_fps_num=period.den;p.i_fps_den=period.num;
    p.i_timebase_num=period.num;p.i_timebase_den=period.den;
    p.b_vfr_input=0;
    p.i_keyint_max=FFMAX(1,av_rescale_q(policy.seconds,(AVRational){1,1},period));
    p.i_bframe=0;p.b_open_gop=0;p.i_frame_reference=1;
    p.b_annexb=0;p.b_repeat_headers=0;
    p.vui.i_sar_width=aspect.num;p.vui.i_sar_height=aspect.den;
    p.vui.i_colorprim=1;p.vui.i_transfer=1;p.vui.i_colmatrix=1;
    p.vui.b_fullrange=0;
    p.rc.i_rc_method=X264_RC_ABR;
    p.rc.i_bitrate=mbps*1000;
    p.rc.i_vbv_max_bitrate=mbps*1500;
    p.rc.i_vbv_buffer_size=mbps*1000;
    p.rc.f_vbv_buffer_init=.9f;
    p.i_log_level=X264_LOG_ERROR;
    if(policy.detail){
        p.rc.f_qcompress=.80f;
        p.analyse.intra|=X264_ANALYSE_I4x4;
        p.analyse.inter|=X264_ANALYSE_PSUB16x16|X264_ANALYSE_I4x4;
    }
    p.pf_blood_reserve=avc_reserve;
    p.b_blood_delivery=1;
    p.i_blood_error_floor=policy.error_floor;
    p.i_blood_hint_limit=policy.hint_limit;
    if(!x264_param_apply_profile(&p,"main"))avc->core=x264_encoder_open(&p);
    x264_param_cleanup(&p);
    REQUIRE(avc->core && !x264_encoder_maximum_delayed_frames(avc->core),
            "Cannot create a synchronous AVC encoder.");
    x264_nal_t *parts=NULL;
    int count=0;
    REQUIRE(x264_encoder_headers(avc->core,&parts,&count)>0 && count>=2 && parts,
            "Missing AVC headers.");
    *config=(SpliceConfig){0};
    for(int i=0;i<count;i++){
        x264_nal_t *part=parts+i;
        REQUIRE(part->p_payload && part->i_payload>=6 &&
                AV_RB32(part->p_payload)==(uint32_t)part->i_payload-4,"Invalid AVC header length.");
        size_t n=part->i_payload-4;
        const uint8_t *data=part->p_payload+4;
        if(part->i_type==NAL_SPS && !config->sps && n<=sizeof avc->sps){
            memcpy(avc->sps,data,n);
            config->sps=avc->sps;
            config->sps_size=n;
        }else if(part->i_type==NAL_PPS && !config->pps && n<=sizeof avc->pps){
            memcpy(avc->pps,data,n);
            config->pps=avc->pps;
            config->pps_size=n;
        }else REQUIRE(part->i_type==NAL_SEI,"Unexpected AVC header.");
    }
    REQUIRE(config->sps && config->pps,"Missing AVC parameter set.");
    return 0;
}

static int avc_send(FreshAVC *avc,AVFrame *frame,AVPacket *out,int view){
    CVPixelBufferRef image=(CVPixelBufferRef)frame->data[3];
    REQUIRE(avc->core && !avc->ready && !out->size && image &&
            CVPixelBufferGetPlaneCount(image)==2 &&
            CVPixelBufferGetPixelFormatType(image)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            "The AVC input surface is invalid.");
    x264_picture_t src,got;
    x264_picture_init(&src);
    x264_picture_init(&got);
    src.i_pts=frame->pts;
    src.opaque=out;
    src.i_blood_transform=view;
    src.i_type=frame->pict_type==AV_PICTURE_TYPE_I?X264_TYPE_IDR:X264_TYPE_AUTO;
    src.img.i_plane=2;
    src.img.i_csp=X264_CSP_NV12;
    REQUIRE(!CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly),
            "Cannot lock the decoded surface.");
    int valid=1;
    for(int i=0;i<2;i++){
        src.img.plane[i]=CVPixelBufferGetBaseAddressOfPlane(image,i);
        size_t stride=CVPixelBufferGetBytesPerRowOfPlane(image,i);
        if(!src.img.plane[i] || stride<(size_t)frame->width || stride>INT_MAX ||
           CVPixelBufferGetHeightOfPlane(image,i)<((size_t)frame->height>>i)){valid=0;break;}
        src.img.i_stride[i]=(int)stride;
    }
    x264_nal_t *parts=NULL;
    int count=0;
    int bytes=valid?x264_encoder_encode(avc->core,&parts,&count,&src,&got):-1;
    CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
    REQUIRE(count>0 && parts && bytes>0 && bytes<=32<<20 && got.i_pts==frame->pts &&
            got.i_dts==frame->pts && (src.i_type!=X264_TYPE_IDR || got.b_keyframe),
            "The AVC encoder did not return the requested picture.");
    int shared=out->data!=NULL;
    if(shared){
        REQUIRE(out->buf && out->size>=bytes && got.opaque==out,"Bad AVC reservation.");
        out->size=bytes;
        memset(out->data+bytes,0,AV_INPUT_BUFFER_PADDING_SIZE);
    }else CHECK(fresh_new_packet(out,bytes));
    int at=0;
    for(int j=0;j<count;j++){
        int n=parts[j].i_payload;
        REQUIRE(parts[j].p_payload && n>=5 && n<=bytes-at,"Invalid AVC access unit.");
        if(shared){
            REQUIRE(parts[j].p_payload==out->data+at,"Unexpected AVC packet address.");
        }else memcpy(out->data+at,parts[j].p_payload,n);
        at+=n;
    }
    REQUIRE(at==bytes,"Incomplete AVC access unit.");
    out->dts=out->pts=got.i_pts;
    out->flags=got.b_keyframe?AV_PKT_FLAG_KEY:0;
    avc->ready=1;
    return 0;
}
static int avc_receive(FreshAVC *avc){
    if(!avc->ready)return AVERROR(EAGAIN);
    avc->ready=0;
    return 0;
}
static void avc_close(FreshAVC *avc){
    if(avc->core)x264_encoder_close(avc->core);
    avc->core=NULL;
}
