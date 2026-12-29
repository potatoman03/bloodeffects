// Single-owner VideoToolbox session. Encode callbacks only retain their
// sample and wake one preassigned slot. The worker retires them in order.
// CompleteFrames at each closed group bounds output without a second GOP.
enum { APPLE_SLOTS=8 };
typedef struct {
    dispatch_semaphore_t ready;
    OSStatus error;
    CMSampleBufferRef sample;
    CMTime expected;
} AppleTicket;
typedef struct {
    VTCompressionSessionRef session;
    CMFormatDescriptionRef description;
    AppleTicket tickets[APPLE_SLOTS];
    CFDictionaryRef force;
    int head,size;
} AppleStream;

static void apple_result(void *ctx,void *ref,OSStatus err,VTEncodeInfoFlags info,CMSampleBufferRef sample){
    (void)ctx;
    AppleTicket *slot=ref;
    slot->error=err;
    if(sample && !err && !(info&kVTEncodeInfo_FrameDropped))slot->sample=(CMSampleBufferRef)CFRetain(sample);
    dispatch_semaphore_signal(slot->ready);
}
static void apple_close(AppleStream *s){
    if(s->session){
        VTCompressionSessionCompleteFrames(s->session,kCMTimeInvalid);
        VTCompressionSessionInvalidate(s->session);
        CFRelease(s->session);
    }
    if(s->force)CFRelease(s->force);
    if(s->description)CFRelease(s->description);
    for(int i=0;i<APPLE_SLOTS;i++){
        AppleTicket *t=&s->tickets[i];
        if(t->sample)CFRelease(t->sample);
        if(t->ready)dispatch_release(t->ready);
    }
    *s=(AppleStream){0};
}
static int apple_option(VTCompressionSessionRef s,CFStringRef key,CFTypeRef value){
    OSStatus status=VTSessionSetProperty(s,key,value);
    if(!status)return 0;
    char name[128]={0};
    CFStringGetCString(key,name,sizeof name,kCFStringEncodingUTF8);
    fprintf(stderr,"Hardware encoder setting %s unavailable (%d).\n",name,(int)status);
    return -1;
}
static int apple_integer(VTCompressionSessionRef s,CFStringRef key,int value){
    CFNumberRef number=CFNumberCreate(NULL,kCFNumberIntType,&value);
    if(!number)return -1;
    int rc=apple_option(s,key,number);
    CFRelease(number);
    return rc;
}
static CFDictionaryRef apple_pair(CFStringRef key,CFTypeRef value){
    return CFDictionaryCreate(NULL,(const void **)&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
}
static int apple_open(AppleStream *s,int width,int height,int mbps,int vlc){
    for(int j=0;j<APPLE_SLOTS;j++){
        s->tickets[j].ready=dispatch_semaphore_create(0);
        REQUIRE(s->tickets[j].ready,"Cannot create a video completion ticket.");
    }
    s->force=apple_pair(kVTEncodeFrameOptionKey_ForceKeyFrame,kCFBooleanTrue);
    REQUIRE(s->force,"Cannot force independent video groups.");
    CFDictionaryRef spec=apple_pair(kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder,kCFBooleanTrue);
    REQUIRE(spec,"Cannot allocate hardware options.");
    OSStatus rc=VTCompressionSessionCreate(NULL,width,height,kCMVideoCodecType_H264,spec,
        NULL,NULL,apple_result,NULL,&s->session);
    CFRelease(spec);
    REQUIRE(!rc && s->session,"Cannot create a hardware H.264 session.");
    VTCompressionSessionRef v=s->session;
    CHECK(apple_option(v,kVTCompressionPropertyKey_ProfileLevel,kVTProfileLevel_H264_Main_AutoLevel));
    CHECK(apple_option(v,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse));
    CHECK(apple_option(v,kVTCompressionPropertyKey_RealTime,kCFBooleanTrue));
    CHECK(apple_option(v,kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality,kCFBooleanTrue));
    int interval=(int)FFMAX(1,av_rescale_q(policy.seconds,(AVRational){1,1},period));
    CHECK(apple_integer(v,kVTCompressionPropertyKey_MaxKeyFrameInterval,interval));
    double fps=av_q2d(av_inv_q(period));
    CFNumberRef rate=CFNumberCreate(NULL,kCFNumberDoubleType,&fps);
    REQUIRE(rate,"Cannot set the hardware frame rate.");
    int ok=apple_option(v,kVTCompressionPropertyKey_ExpectedFrameRate,rate);
    CFRelease(rate);
    CHECK(ok);
    CHECK(apple_integer(v,kVTCompressionPropertyKey_AverageBitRate,mbps*1000000));
    CHECK(apple_option(v,kVTCompressionPropertyKey_H264EntropyMode,vlc?kVTH264EntropyMode_CAVLC:kVTH264EntropyMode_CABAC));
    CHECK(apple_option(v,kVTCompressionPropertyKey_ColorPrimaries,kCVImageBufferColorPrimaries_ITU_R_709_2));
    CHECK(apple_option(v,kVTCompressionPropertyKey_TransferFunction,kCVImageBufferTransferFunction_ITU_R_709_2));
    CHECK(apple_option(v,kVTCompressionPropertyKey_YCbCrMatrix,kCVImageBufferYCbCrMatrix_ITU_R_709_2));
    REQUIRE(!VTCompressionSessionPrepareToEncodeFrames(v),"Cannot prepare hardware for H.264 output.");
    return 0;
}
static int apple_send(AppleStream *s,const AVFrame *f){
    REQUIRE(s->size<APPLE_SLOTS && f->format==AV_PIX_FMT_VIDEOTOOLBOX && f->data[3],
            "Hardware H.264 input queue overflow.");
    AppleTicket *slot=&s->tickets[(s->head+s->size)%APPLE_SLOTS];
    slot->expected=CMTimeMake(f->pts*period.num,period.den);
    VTEncodeInfoFlags flags=0;
    OSStatus rc=VTCompressionSessionEncodeFrame(s->session,(CVPixelBufferRef)f->data[3],
        slot->expected,CMTimeMake(period.num,period.den),f->pict_type==AV_PICTURE_TYPE_I?s->force:NULL,slot,&flags);
    REQUIRE(!rc && !(flags&kVTEncodeInfo_FrameDropped),"Apple's encoder rejected a frame.");
    s->size++;
    return 0;
}
static int apple_receive(AppleStream *s,AVPacket *pkt,SpliceConfig *format,int end,int64_t index){
    if(!s->size)return end?AVERROR_EOF:AVERROR(EAGAIN);
    AppleTicket *ticket=&s->tickets[s->head];
    dispatch_time_t wait=(end || s->size>=APPLE_SLOTS)?dispatch_time(DISPATCH_TIME_NOW,15LL*NSEC_PER_SEC):DISPATCH_TIME_NOW;
    if(dispatch_semaphore_wait(ticket->ready,wait)){
        if(!end && s->size<APPLE_SLOTS)return AVERROR(EAGAIN);
        return problem("Timed out waiting for the hardware encoder",AVERROR(ETIMEDOUT));
    }
    CMSampleBufferRef sample=ticket->sample;
    REQUIRE(!ticket->error && sample && CMSampleBufferGetNumSamples(sample)==1 &&
            CMSampleBufferDataIsReady(sample) &&
            CMTimeCompare(CMSampleBufferGetPresentationTimeStamp(sample),ticket->expected)==0,
            "Apple's encoder dropped or retimed a picture.");
    CMFormatDescriptionRef desc=CMSampleBufferGetFormatDescription(sample);
    REQUIRE(desc && CMFormatDescriptionGetMediaSubType(desc)==kCMVideoCodecType_H264,"Hardware output format changed.");
    if(desc!=s->description){
        CFDictionaryRef atoms=CMFormatDescriptionGetExtension(desc,kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
        CFDataRef avcc=atoms?CFDictionaryGetValue(atoms,CFSTR("avcC")):NULL;
        SpliceConfig check={0};
        REQUIRE(avcc && CFGetTypeID(avcc)==CFDataGetTypeID() &&
                !splice_parse_avcc(CFDataGetBytePtr(avcc),CFDataGetLength(avcc),&check),
                "Unsupported hardware AVC sample description.");
        if(!s->description){
            s->description=(CMFormatDescriptionRef)CFRetain(desc);
            *format=check;
        }else REQUIRE(splice_match(format,check.sps,check.sps_size) &&
                       splice_match(format,check.pps,check.pps_size),
                       "The hardware encoder changed format during export.");
    }
    CMBlockBufferRef bytes=CMSampleBufferGetDataBuffer(sample);
    size_t size=bytes?CMBlockBufferGetDataLength(bytes):0;
    REQUIRE(size>4 && size<=(32u<<20),"Invalid hardware video sample.");
    CHECK(fresh_new_packet(pkt,(int)size));
    REQUIRE(!CMBlockBufferCopyDataBytes(bytes,0,size,pkt->data),"Failed to copy the compressed video sample.");
    int vcl=0;
    for(size_t i=0;i<size;){
        REQUIRE(size-i>=5,"Invalid unit in hardware H.264.");
        uint32_t n=AV_RB32(pkt->data+i);
        REQUIRE(n && n<=size-i-4,"Invalid compressed picture size.");
        unsigned type=pkt->data[i+4]&31;
        REQUIRE(type==1 || type==5 || type==6 || type==9 || type==12,"Unrecognized hardware H.264 unit.");
        if(type==5 || type==1){
            REQUIRE(!vcl || vcl==(int)type,"Inconsistent video slice type.");
            vcl=(int)type;
        }
        i+=4+n;
    }
    REQUIRE(vcl,"No picture in a hardware output sample.");
    pkt->pts=pkt->dts=index;
    pkt->flags=vcl==5?AV_PKT_FLAG_KEY:0;
    CFRelease(ticket->sample);ticket->sample=NULL;
    s->head=(s->head+1)%APPLE_SLOTS;
    s->size--;
    return 0;
}
