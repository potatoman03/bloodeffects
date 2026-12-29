// Fresh H.264 output from a VideoToolbox decode. libx264 reads the locked
// bi-planar surface directly. Release it only after its final AVBuffer ref.
// There is no full-frame RGB conversion, intermediate MOV or render cache.
static int cpu_output;
static struct {
    int slices,depth,seconds,workers,hardware,error_floor,hint_limit,detail;
} policy;

static int cpu_configure(AVCodecContext *encoder,int mbps,int split){
    long cores=sysconf(_SC_NPROCESSORS_ONLN);
    int workers=(int)FFMIN(16,FFMAX(1,cores-2));
    if(split)workers=policy.slices;
    // A cap can reduce the thread count of a standalone CPU encode.
    // Parallel jobs have their own per-lane budget computed in Blood.
    const char *value=split?NULL:getenv("BLOOD_CPU_WORKERS");
    if(value && *value){
        char *end;
        long n=strtol(value,&end,10);
        REQUIRE(!*end && n>=1 && n<=24,"Use 1 to 24 CPU workers.");
        workers=(int)n;
    }
    workers=FFMIN(workers,FFMAX(1,encoder->height/64));
    encoder->thread_count=workers;
    encoder->pix_fmt=AV_PIX_FMT_NV12;
    encoder->rc_max_rate=encoder->bit_rate;
    encoder->rc_buffer_size=(int)encoder->bit_rate;
    encoder->rc_initial_buffer_occupancy=(int)(encoder->bit_rate*9/10);
    encoder->flags|=AV_CODEC_FLAG_CLOSED_GOP;
    CHECK(av_opt_set(encoder->priv_data,"preset","ultrafast",0));
    CHECK(av_opt_set(encoder->priv_data,"tune","zerolatency",0));
    if(split)CHECK(av_opt_set(encoder->priv_data,"forced-idr","1",0));
    char params[512];
    if(split)encoder->rc_max_rate=encoder->bit_rate*3/2;
    snprintf(params,sizeof params,"sliced-threads=1:scenecut=0:ref=1:force-cfr=1:nal-hrd=%s:cabac=0:weightp=%d",
             split?"none":"cbr",!split);
    if(split){
        strlcat(params,":annexb=0",sizeof params);
        // Give a newly started encoder some extra bits for its first IDR
        // and immediate dependents, while keeping rate control enabled.
        // Fixed QP ceilings cause unbounded overshoot on detailed scenes.
    }
    CHECK(av_opt_set(encoder->priv_data,"x264-params",params,0));
    fprintf(stderr,"CPU H.264 encoder, %d slice workers, %d Mbps. All output frames encoded.\n",workers,mbps);
    return 0;
}

static void cpu_unlock(void *opaque,uint8_t *memory){
    (void)memory;
    CVPixelBufferRef image=opaque;
    CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
    CVPixelBufferRelease(image);
}
static void cpu_release_plane(void *opaque,uint8_t *memory){
    (void)memory;
    AVBufferRef *luma=opaque;
    av_buffer_unref(&luma);
}
static int cpu_submit(AVCodecContext *encoder,AVFrame *frame){
    CVPixelBufferRef image=(CVPixelBufferRef)frame->data[3];
    REQUIRE(image && CVPixelBufferGetPixelFormatType(image)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
            CVPixelBufferGetPlaneCount(image)==2 && CVPixelBufferGetWidth(image)==(size_t)encoder->width &&
            CVPixelBufferGetHeight(image)==(size_t)encoder->height,
            "CPU H.264 output requires 8-bit, limited range NV12.");
    AVFrame *raw=av_frame_alloc();
    REQUIRE(raw,"Could not allocate a CPU frame descriptor.");
    if(CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly)){
        av_frame_free(&raw);
        return problem("Could not read a decoded surface",0);
    }
    CVPixelBufferRetain(image);
    raw->format=AV_PIX_FMT_NV12;
    raw->pict_type=frame->pict_type;
    raw->width=encoder->width;raw->height=encoder->height;
    raw->pts=frame->pts;raw->time_base=period;raw->duration=1;
    raw->color_range=encoder->color_range;raw->colorspace=encoder->colorspace;
    raw->color_trc=encoder->color_trc;raw->color_primaries=encoder->color_primaries;
    for(int plane=0;plane<2;plane++){
        size_t stride=CVPixelBufferGetBytesPerRowOfPlane(image,plane);
        raw->data[plane]=CVPixelBufferGetBaseAddressOfPlane(image,plane);
        if(!raw->data[plane] || stride<(size_t)raw->width || stride>INT_MAX ||
           CVPixelBufferGetHeightOfPlane(image,plane)<((size_t)raw->height>>plane)){
            cpu_unlock(image,NULL);
            av_frame_free(&raw);
            return problem("Invalid hardware plane layout",0);
        }
        raw->linesize[plane]=(int)stride;
    }
    raw->buf[0]=av_buffer_create(raw->data[0],(size_t)raw->linesize[0]*raw->height,cpu_unlock,image,AV_BUFFER_FLAG_READONLY);
    if(!raw->buf[0]){
        cpu_unlock(image,NULL);
        av_frame_free(&raw);
        return problem("Cannot retain the decoded surface",AVERROR(ENOMEM));
    }
    AVBufferRef *backing=av_buffer_ref(raw->buf[0]);
    if(backing)raw->buf[1]=av_buffer_create(raw->data[1],(size_t)raw->linesize[1]*(raw->height/2),
        cpu_release_plane,backing,AV_BUFFER_FLAG_READONLY);
    if(!raw->buf[1]){
        av_buffer_unref(&backing);
        av_frame_free(&raw);
        return problem("Cannot retain the chroma plane",AVERROR(ENOMEM));
    }
    int r=avcodec_send_frame(encoder,raw);
    av_frame_free(&raw);
    CHECK(r);
    return 0;
}
