// Fresh parallel delivery. One reader, one audio encoder and one publisher.
// Independent video groups run on private hardware decoders. The bounded
// ring owns compressed packets only, never an entire GOP of raw frames.
#include "cabac.inc"
#include "packetmem.inc"
#include "validate_slices.inc"
#include "apple.inc"
#include "hevc_input.inc"
#include "fresh_avc.inc"
#include <stdatomic.h>
enum { FRESH_LANES=18,FRESH_DEPTH=24,FRESH_GROUP=240 };

typedef struct Worker {
    dispatch_queue_t queue;
    FastState decoder;
    FreshAVC avc;
    AVFrame *raw,*hold[4];
    int release_at[4];
    AVPacket *packet;
    SpliceConfig config;
    CVPixelBufferPoolRef pool;
    int hardware;
    int64_t frames,sent;
    AppleStream stream;
    uint64_t bytes,elapsed,encode_ns,decode_ns,effect_ns,convert_ns;
} Worker;
typedef struct Block {
    Worker *worker;
    dispatch_semaphore_t done,note;
    int published;
    AVPacket *sample[FRESH_GROUP];
    int effect[FRESH_GROUP],want[FRESH_GROUP];
    uint8_t present[FRESH_GROUP],selected[FRESH_GROUP];
    int64_t stamp[FRESH_GROUP],slice_start,first_dts;
    int count,requested,saved,status,picture;
    int64_t first,source,byte_count,stored;
} Block;
static struct {
    Worker lane[FRESH_LANES];
    Block ring[FRESH_DEPTH];
    int64_t submitted,dispatched,released,queued_input;
    int mbps,width,height,delay;
    AVRational aspect;
    SpliceConfig common,source_config;
    int hevc,prores;
    HEVCParameters hevc_config;
    int ready,started,lanes,depth;
    char history[4097];
    int sound_size,sound_count,chunk;
    AVPacket *sound[16384];
    uint64_t blocked,mux;
    int timing,vlc;
    _Atomic int failed;
} fresh;
static int mux(AVPacket *,AVStream *,AVRational);

static inline uint64_t fresh_clock(void){
    return fresh.timing?clock_gettime_nsec_np(CLOCK_MONOTONIC):0;
}
int64_t be_cores(void){
    return FFMAX(1,sysconf(_SC_NPROCESSORS_ONLN));
}
int32_t be_configure(const int64_t *values,size_t n){
    REQUIRE(!fresh.ready && values && n==8 && values[0]>=1 && values[0]<=24 &&
            values[1]>=2 && values[1]<=FRESH_DEPTH && values[2]>=1 && values[2]<=2 &&
            values[3]>=0 && values[3]<=1 && values[4]>=1 && values[4]<FRESH_LANES &&
            values[4]<values[1] && values[4]+values[3]>=2 &&
            values[5]>=0 && values[5]<=512 && values[6]>=0 && values[6]<=2048 &&
            values[7]>=0 && values[7]<=1,
            "Invalid parallel export settings.");
    policy.slices=(int)values[0];policy.depth=(int)values[1];
    policy.seconds=(int)values[2];policy.hardware=(int)values[3];
    policy.workers=(int)values[4];
    policy.error_floor=(int)values[5];policy.hint_limit=(int)values[6];
    policy.detail=(int)values[7];
    return 0;
}
static int fresh_layout(void){
    fresh.timing=!!getenv("BLOOD_TIMING");
    fresh.chunk=4;
    fresh.vlc=1;
    fresh.lanes=policy.hardware+policy.workers;
    fresh.depth=policy.depth;
    REQUIRE(fresh.lanes>=2 && fresh.lanes<=FRESH_LANES &&
            fresh.depth>=fresh.lanes && fresh.depth<=FRESH_DEPTH,
            "Missing parallel encoder plan.");
    return 0;
}

// Accept only the slice syntax emitted by these particular codec settings.
// Both use PPS 0, CAVLC, one reference, no weights, deblocking syntax on,
// zero initial QP offsets, 5-bit frame number and 6-bit picture order.
static int fresh_syntax(SpliceConfig *c){
    const uint8_t expected[]={fresh.vlc?0xce:0xee,0x3c,0x80};
    if(c->pps_size!=4 || memcmp(c->pps+1,expected,sizeof expected) || c->sps_size<8 ||
       c->sps[1]!=77 || c->sps[3]>62)return 0;
    Header h={0};
    header_open(&h,c->sps+4,(unsigned)c->sps_size-4);
    if(get_ue(&h)!=0 || get_ue(&h)!=1 || get_ue(&h)!=0 || get_ue(&h)!=2)return 0;
    if(get_ue(&h)!=1 || bits_get(&h,1))return 0;
    unsigned width=get_ue(&h),height=get_ue(&h);
    if(width+1!=((unsigned)fresh.width+15)/16 || height+1!=((unsigned)fresh.height+15)/16 ||
       bits_get(&h,1)!=1 || bits_get(&h,1)!=1)return 0;
    unsigned right=0,bottom=0;
    if(bits_get(&h,1)){
        if(get_ue(&h))return 0;
        right=get_ue(&h);
        if(get_ue(&h))return 0;
        bottom=get_ue(&h);
    }
    return h.ok && (width+1)*16==(unsigned)fresh.width+right*2 &&
           (height+1)*16==(unsigned)fresh.height+bottom*2;
}
static int fresh_codec(Worker *w){
    if(w->hardware)return apple_open(&w->stream,fresh.width,fresh.height,fresh.mbps,fresh.vlc);
    CHECK(avc_start(&w->avc,&w->config,fresh.width,fresh.height,fresh.aspect,fresh.mbps));
    fprintf(stderr,"CPU H.264 encoder, %d slice workers, %d Mbps. All output frames encoded.\n",
            FFMIN(policy.slices,FFMAX(1,fresh.height/64)),fresh.mbps);
    if(!fresh_syntax(&w->config)){
        if(getenv("BLOOD_TRACE_LAYOUT")){
            fprintf(stderr,"Unexpected %s AVC parameters: ",w->hardware?"hardware":"CPU");
            for(size_t i=0;i<FFMIN(w->config.sps_size,64);i++)fprintf(stderr,"%02x",w->config.sps[i]);
            fputc(' ',stderr);
            for(size_t i=0;i<FFMIN(w->config.pps_size,32);i++)fprintf(stderr,"%02x",w->config.pps[i]);
            fputc('\n',stderr);
        }
        return problem("Use a single encoder for this AVC format",AVERROR_INVALIDDATA);
    }
    return 0;
}
// Some sound is ready before the first picture. Keep these compressed
// packets until real output establishes the AVC description. No pre-roll
// encode, filler frame or warm session is required to initialize the MP4.
static int fresh_audio(AVPacket *p){
    REQUIRE(fresh.sound_count<16384 && p->size>0 && p->size<=((16<<20)-fresh.sound_size),
            "Too much audio precedes the first parallel picture.");
    AVPacket *copy=av_packet_alloc();
    REQUIRE(copy,"Could not buffer initial audio.");
    fresh.sound[fresh.sound_count++]=copy;
    fresh.sound_size+=p->size;
    av_packet_move_ref(copy,p);
    return 0;
}
static int fresh_header(void){
    Worker *w=&fresh.lane[0];
    REQUIRE(w->config.sps && w->config.pps && fresh_syntax(&w->config),
        "Incompatible H.264 syntax. Choose a single encoder.");
    AVCodecParameters *p=vout->codecpar;
    p->codec_type=AVMEDIA_TYPE_VIDEO;p->codec_id=AV_CODEC_ID_H264;
    p->width=fresh.width;p->height=fresh.height;
    p->format=AV_PIX_FMT_YUV420P;p->color_range=AVCOL_RANGE_MPEG;
    p->field_order=AV_FIELD_PROGRESSIVE;
    p->profile=AV_PROFILE_H264_MAIN;p->level=w->config.sps[3];
    p->color_space=AVCOL_SPC_BT709;p->color_trc=AVCOL_TRC_BT709;
    p->color_primaries=AVCOL_PRI_BT709;
    p->sample_aspect_ratio=fresh.aspect;p->bit_rate=(int64_t)fresh.mbps*1000000;
    // If every lane is software, their parameter sets must be identical.
    // Mixed output uses the hardware description after layout checks.
    if(!policy.hardware)for(int j=1;j<fresh.lanes;j++){
        SpliceConfig x=fresh.lane[j].config;
        REQUIRE(x.sps_size==w->config.sps_size && x.pps_size==w->config.pps_size &&
            !memcmp(x.sps,w->config.sps,x.sps_size) && !memcmp(x.pps,w->config.pps,x.pps_size),
            "Inconsistent AVC headers across independent encoders.");
    }
    SpliceConfig c=w->config;
    size_t size=11+c.sps_size+c.pps_size;
    uint8_t *avcc=av_mallocz(size+AV_INPUT_BUFFER_PADDING_SIZE);
    REQUIRE(avcc,"Cannot build an AVC sample description.");
    avcc[0]=1;memcpy(avcc+1,c.sps+1,3);avcc[4]=255;avcc[5]=225;
    AV_WB16(avcc+6,c.sps_size);memcpy(avcc+8,c.sps,c.sps_size);
    avcc[8+c.sps_size]=1;AV_WB16(avcc+9+c.sps_size,c.pps_size);
    memcpy(avcc+11+c.sps_size,c.pps,c.pps_size);
    av_freep(&p->extradata);
    p->extradata=avcc;p->extradata_size=(int)size;
    p->codec_tag=MKTAG('a','v','c','1');
    // The media engine chooses a level from frame size and frame rate.
    // x264 can require a higher level for its rate-control buffer. Declare
    // the larger operating envelope in both avcC and the single output SPS.
    for(int i=1;i<fresh.lanes;i++)
        p->level=FFMAX(p->level,(int)fresh.lane[i].config.sps[3]);
    avcc[3]=avcc[11]=(uint8_t)p->level;
    CHECK(splice_parse_avcc(avcc,size,&fresh.common));
    if(bridge_active){
        REQUIRE(!fresh.sound_count,"A native video job unexpectedly contained audio.");
        CHECK(bridge_header(p));
    }else CHECK(avformat_write_header(out,NULL));
    fresh.started=1;
    for(int j=0;j<fresh.sound_count;j++){
        CHECK(mux(fresh.sound[j],aout,audio_unit));
        av_packet_free(&fresh.sound[j]);
    }
    fresh.sound_count=fresh.sound_size=0;
    return 0;
}

static int fresh_source(const AVCodecParameters *p){
    SpliceConfig sets={0};
    fresh.hevc=p->codec_id==AV_CODEC_ID_HEVC;
    fresh.prores=p->codec_id==AV_CODEC_ID_PRORES;
    if(fresh.prores){
        REQUIRE(p->format==AV_PIX_FMT_YUV422P10LE && p->color_range==AVCOL_RANGE_MPEG &&
                p->color_trc==AVCOL_TRC_BT709 && p->color_primaries==AVCOL_PRI_BT709 &&
                !p->video_delay,"Parallel ProRes input needs a fully tagged Rec.709 422 master.");
    }else if(fresh.hevc){
        REQUIRE(p->codec_tag==MKTAG('h','v','c','1') && p->extradata_size>=23 &&
                fresh_hevc_description(p->extradata,p->extradata_size,&fresh.hevc_config),
                "Parallel HEVC input needs a single fixed hvc1 sample description.");
    }else{
        REQUIRE(p->codec_id==AV_CODEC_ID_H264 && p->codec_tag==MKTAG('a','v','c','1') &&
                !splice_parse_avcc(p->extradata,p->extradata_size,&sets),
                "Parallel export needs one fixed AVC or HEVC description.");
    }
    REQUIRE((fresh.prores || p->format==AV_PIX_FMT_YUV420P) && p->video_delay>=0 && p->video_delay<=4 &&
            !(p->width%2) && !(p->height%2) && p->width>=320 && p->height>=240 &&
            (p->field_order==AV_FIELD_UNKNOWN || p->field_order==AV_FIELD_PROGRESSIVE) &&
            p->color_range!=AVCOL_RANGE_JPEG && p->color_space==AVCOL_SPC_BT709 &&
            (p->color_trc==AVCOL_TRC_UNSPECIFIED || p->color_trc==AVCOL_TRC_BT709) &&
            (p->color_primaries==AVCOL_PRI_UNSPECIFIED || p->color_primaries==AVCOL_PRI_BT709),
            "Parallel export needs progressive 8-bit Rec.709 AVC or HEVC with closed groups and up to four delayed pictures. Choose CPU or Main for other sources.");
    fresh.source_config=sets;
    return 0;
}

// Before reading the first sample, remember exactly what the MOV container
// reported. Restrict the shortcut to the same fixed AVC configuration.
// matching_track additionally checks dimensions, time base, codec tags,
// a byte-for-byte match on codec headers, audio rate and channel layout.
// A different description always takes the full inspection path.
typedef struct {
    int ok,format,field,range,space,primaries,transfer,chroma,delay,bits;
    int profile,level;
    AVRational sample_aspect,stream_aspect;
} TrackHints;

static TrackHints container_hints(const AVStream *v){
    const AVCodecParameters *p=v->codecpar;
    return (TrackHints){
        .ok=p->codec_id==AV_CODEC_ID_H264 && p->codec_tag==MKTAG('a','v','c','1') &&
            p->extradata_size>7 && p->nb_coded_side_data==0 &&
            (p->format==AV_PIX_FMT_NONE || p->format==AV_PIX_FMT_YUV420P),
        .format=p->format, .field=p->field_order,.range=p->color_range,.space=p->color_space,
        .primaries=p->color_primaries,.transfer=p->color_trc,.chroma=p->chroma_location,
        .delay=p->video_delay,.bits=p->bits_per_raw_sample,.profile=p->profile,.level=p->level,
        .sample_aspect=p->sample_aspect_ratio,.stream_aspect=v->sample_aspect_ratio};
}
static TrackHints first_file,decoded_file;
static int accept_hints(const AVStream *v){
    TrackHints b=container_hints(v),a=first_file;
    return b.ok && a.ok && decoded_file.ok &&
        a.format==b.format && a.field==b.field && a.range==b.range && a.space==b.space &&
        a.primaries==b.primaries && a.transfer==b.transfer && a.chroma==b.chroma &&
        a.delay==b.delay && a.bits==b.bits && a.profile==b.profile && a.level==b.level &&
        a.sample_aspect.num==b.sample_aspect.num && a.sample_aspect.den==b.sample_aspect.den &&
        a.stream_aspect.num==b.stream_aspect.num && a.stream_aspect.den==b.stream_aspect.den;
}
static void apply_hints(AVCodecParameters *p){
    TrackHints h=decoded_file;
    p->format=h.format;
    p->field_order=h.field;
    p->color_range=h.range;
    p->color_space=h.space;
    p->color_primaries=h.primaries;
    p->color_trc=h.transfer;
    p->chroma_location=h.chroma;
    p->video_delay=h.delay;
}

static int fresh_open(int mbps){
    first_file=container_hints(video);
    CHECK(inspect_tracks());
    const AVCodecParameters *p=video->codecpar;
    CHECK(fresh_source(p));
    decoded_file=container_hints(video);
    fresh.delay=p->video_delay;
    CHECK(fresh_layout());
    fresh.mbps=mbps;fresh.width=p->width;fresh.height=p->height;fresh.aspect=p->sample_aspect_ratio;
    for(int i=0;i<fresh.lanes;i++){
        Worker *w=fresh.lane+i;
        w->hardware=policy.hardware && i==0;
        w->queue=dispatch_queue_create("local.bloodencoder.video",DISPATCH_QUEUE_SERIAL);
        w->raw=av_frame_alloc();w->packet=av_packet_alloc();
        REQUIRE(w->queue && w->raw && w->packet && create_fast_state(&w->decoder,p),
            "Could not start a parallel video decoder. Try a single encoder.");
        CHECK(fresh_codec(w));
    }
    for(int i=0;i<fresh.depth;i++){
        fresh.ring[i].done=dispatch_semaphore_create(0);
        fresh.ring[i].note=dispatch_semaphore_create(0);
        REQUIRE(fresh.ring[i].done && fresh.ring[i].note,"Cannot create the completion queue.");
    }
    fresh.ready=1;
    fprintf(stderr,"Fresh export with %d CPU encoders%s. VideoToolbox decode.\n",
            policy.workers,policy.hardware?" and one media engine":"");
    return 0;
}

static int fresh_render(Worker *w,AVFrame *f,int effect){
    CVPixelBufferRef src=(CVPixelBufferRef)f->data[3],dst=NULL;
    int x=f->width,y=f->height;
    uint32_t fmt=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    REQUIRE(x==fresh.width && y==fresh.height && src && CVPixelBufferGetPixelFormatType(src)==fmt &&
            CVPixelBufferGetPlaneCount(src)==2,"Unexpected hardware frame layout.");
    if(!effect)return 0;
    if(!w->pool){
        const void *keys[]={kCVPixelBufferWidthKey,kCVPixelBufferHeightKey,
            kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferIOSurfacePropertiesKey};
        const void *vals[]={CFNumberCreate(NULL,kCFNumberIntType,&x),CFNumberCreate(NULL,kCFNumberIntType,&y),
            CFNumberCreate(NULL,kCFNumberIntType,&fmt),CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks)};
        CFDictionaryRef dict=CFDictionaryCreate(NULL,keys,vals,4,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        CVReturn rc=CVPixelBufferPoolCreate(NULL,NULL,dict,&w->pool);
        CFRelease(dict);for(int i=0;i<4;i++)CFRelease(vals[i]);
        REQUIRE(!rc && w->pool,"Cannot allocate a private effect pool.");
    }
    int count=w->hardware?8:3;
    const void *key=kCVPixelBufferPoolAllocationThresholdKey;
    const void *value=CFNumberCreate(NULL,kCFNumberIntType,&count);
    CFDictionaryRef ceiling=CFDictionaryCreate(NULL,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    CFRelease(value);
    uint64_t deadline=clock_gettime_nsec_np(CLOCK_MONOTONIC)+3000000000ULL;
    while(!interrupted){
        CVReturn r=CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL,w->pool,ceiling,&dst);
        if(!r && dst)break;
        if(r!=kCVReturnWouldExceedAllocationThreshold || clock_gettime_nsec_np(CLOCK_MONOTONIC)>=deadline)break;
        struct timespec pause={0,500000};nanosleep(&pause,NULL);
    }
    CFRelease(ceiling);
    REQUIRE(dst,"Parallel renderer ran out of effect surfaces.");
    CVBufferRemoveAllAttachments(dst);
    if(render_nv12(src,dst,x,y,fmt,effect)<0)return -1;
    av_buffer_unref(&f->buf[0]);
    f->data[3]=(uint8_t *)dst;
    f->buf[0]=av_buffer_create(f->data[3],1,release_rendered,NULL,0);
    if(!f->buf[0]){CVPixelBufferRelease(dst);return -1;}
    return 0;
}

static int block_ready(Block *b){return b->saved==b->requested;}
static int fresh_packets(Block *active,int end){
    Worker *w=active->worker;
    for(;;){
        AVPacket *pkt=w->packet;
        int rc=w->hardware?apple_receive(&w->stream,pkt,&w->config,end,w->frames):avc_receive(&w->avc);
        if(rc==AVERROR(EAGAIN) && !end)return 0;
        if(rc==AVERROR_EOF && end)return 0;
        CHECK(rc);
        Block *b=active;
        int index=b->saved;
        REQUIRE(index<b->requested && pkt->size>0 && pkt->size<=(32<<20) &&
                pkt->pts==w->frames && pkt->dts==pkt->pts,
                "Fresh encoder skipped a frame or reordered video.");
        int key=!!(pkt->flags&AV_PKT_FLAG_KEY);
        REQUIRE(key || b->saved,"A new group did not start with a key frame.");
        if(key)b->picture=0;
        if(!w->hardware){
            REQUIRE(direct_slices(pkt,b->picture),"CPU slice header did not match the selected AVC profile.");
        }
        b->picture++;
        REQUIRE(!b->sample[index]->size,"Video input was still in use.");
        pkt->duration=1;
        pkt->pts=pkt->dts=b->first+b->saved;
        pkt->pos=-1;
        b->byte_count+=pkt->size;
        REQUIRE(b->byte_count<=(384LL<<20),"Reduce the bitrate or use shorter source groups.");
        w->bytes+=pkt->size;
        av_packet_move_ref(b->sample[index],pkt);
        w->frames++;
        b->saved++;
        if(fresh.chunk && (!(b->saved%fresh.chunk) || b->saved==b->requested))
            dispatch_semaphore_signal(b->note);
    }
}
// Retain only the future references. The number of waiting IOSurfaces is
// capped independently of the length of a shot or interval between IDRs.
static int fresh_encode_picture(Block *b,AVFrame *f,int at){
    Worker *w=b->worker;
    uint64_t t=fresh_clock();
    int effect=b->effect[at],view=0;
    // Eligible CPU workers can read rows in the required orientation.
    // The Apple encoder still receives an ordinary NV12 image.
    int x=fresh.width,y=fresh.height;
    if(!w->hardware && (effect==1 || effect==2 || effect==4 || effect==5) &&
       !(x%32) && !(y%16) && x<=8192 && y<=8192 && (int64_t)x*y<=16000000)
        view=effect;
    CHECK(fresh_render(w,f,view?0:effect));
    w->effect_ns+=fresh_clock()-t;
    f->time_base=period;f->pts=w->sent;f->duration=1;
    f->pict_type=at==0?AV_PICTURE_TYPE_I:AV_PICTURE_TYPE_NONE;
    f->flags=0;
    t=fresh_clock();
    CHECK(w->hardware?apple_send(&w->stream,f):avc_send(&w->avc,f,w->packet,view));
    w->sent++;
    w->encode_ns+=fresh_clock()-t;
    t=fresh_clock();
    av_frame_unref(f);
    CHECK(fresh_packets(b,0));
    w->convert_ns+=fresh_clock()-t;
    return 0;
}
static int fresh_present(Block *b,int k,int *next){
    Worker *w=b->worker;
    int at=b->want[k];
    if(at<0)return 0;
    REQUIRE(at>=*next && at<b->requested,"Unexpected display order.");
    if(at!=*next){
        for(int j=0;j<fresh.delay;j++){
            if(!w->hold[j])w->hold[j]=av_frame_alloc();
            REQUIRE(w->hold[j],"Cannot retain a reference picture.");
            if(!w->hold[j]->buf[0]){
                av_frame_move_ref(w->hold[j],w->raw);
                w->release_at[j]=at;
                return 0;
            }
        }
        return problem("This source exceeds the declared display delay",AVERROR_INVALIDDATA);
    }
    CHECK(fresh_encode_picture(b,w->raw,at));
    (*next)++;
    for(;;){
        int j=0;
        while(j<fresh.delay && (!w->hold[j] || !w->hold[j]->buf[0] || w->release_at[j]!=*next))j++;
        if(j==fresh.delay)break;
        CHECK(fresh_encode_picture(b,w->hold[j],*next));
        (*next)++;
    }
    return 0;
}
static int fresh_process(Block *b){
    Worker *w=b->worker;
    int decoded=0,presented=0;
    for(int i=0;i<=b->count;i++){
        REQUIRE(!interrupted && !atomic_load(&fresh.failed),"Parallel encode interrupted.");
        AVPacket *p=i==b->count?NULL:b->sample[i];
        if(p){p->pts=b->stamp[i];p->dts=b->first_dts+i;}
        uint64_t t=fresh_clock();
        CHECK(submit_fast(&w->decoder,p,period,!p));
        w->decode_ns+=fresh_clock()-t;
        if(p){b->byte_count-=p->size;av_packet_unref(p);}
        for(;;){
            AVFrame *f=w->raw;
            av_frame_unref(f);
            t=fresh_clock();
            int available=receive_fast(&w->decoder,f,period);
            w->decode_ns+=fresh_clock()-t;
            CHECK(available);
            if(!available)break;
            int k=decoded++;
            REQUIRE(k<b->count && f->pts==b->stamp[k],"Wrong picture in a parallel decoder.");
            CHECK(fresh_present(b,k,&presented));
        }
    }
    if(w->hardware){
        REQUIRE(!VTCompressionSessionCompleteFrames(w->stream.session,kCMTimeInvalid),
                "Hardware encoder did not finish the group.");
        CHECK(fresh_packets(b,1));
    }
    REQUIRE(decoded==b->count && presented==b->requested && block_ready(b),"Incomplete parallel group.");
    return 0;
}
static void fresh_signal(Block *b,int status){
    b->status=status;
    if(status<0){
        atomic_store(&fresh.failed,1);
        if(fresh.chunk)dispatch_semaphore_signal(b->note);
    }
    dispatch_semaphore_signal(b->done);
}
// A serial lane owns a decoder, the rate history and reference pictures.
// Select it from the logical group number before running the group. Changing
// thread timing must never change which encoder sees a particular picture.
static void fresh_async(void *opaque){
    Block *b=opaque;
    Worker *w=b->worker;
    uint64_t t=fresh_clock();
    int rc=fresh_process(b);
    w->elapsed+=fresh_clock()-t;
    fresh_signal(b,rc);
}

static int fresh_queue(Block *b){
    int cpu=policy.workers;
    int lane=0;
    if(!policy.hardware)lane=fresh.dispatched%cpu;
    else if(cpu>0){
        int take=(int)(fresh.dispatched%(cpu*2+1));
        lane=take?1+((take-1)%cpu):0;
    }
    b->worker=&fresh.lane[lane];
    dispatch_async_f(b->worker->queue,b,fresh_async);
    return 0;
}

static void block_clear(Block *b){
    for(int i=0;i<b->count;i++)av_packet_free(&b->sample[i]);
    dispatch_semaphore_t signal=b->done,note=b->note;
    *b=(Block){.done=signal,.note=note};
}
// Only the publisher calls the muxer. It can release completed packets
// while the owning lane is still encoding the rest of its group. A ready
// signal transfers a contiguous chunk. Done transfers the group itself.
static int publish_parts(Block *b,int stop){
    uint64_t t=fresh_clock();
    if(!fresh.started)CHECK(fresh_header());
    REQUIRE(b->first+b->published==frames_written && stop<=b->requested,
            "Out-of-order group at the publisher.");
    for(;b->published<stop;b->published++){
        AVPacket *p=b->sample[b->published];
        REQUIRE(!interrupted && p && p->size>0 && p->pts==frames_written && p->dts==p->pts,
                "Missing frame in parallel delivery.");
        CHECK(mux(p,vout,period));
        compressed_frames++;
    }
    fresh.mux+=fresh_clock()-t;
    return 0;
}
static int publish_available(Block *b,int wait){
    while(b->published<b->requested && fresh.chunk>0){
        uint64_t t=fresh_clock();
        long rc=dispatch_semaphore_wait(b->note,wait?DISPATCH_TIME_FOREVER:DISPATCH_TIME_NOW);
        fresh.blocked+=fresh_clock()-t;
        if(rc && !wait)return 0;
        REQUIRE(!rc && !atomic_load(&fresh.failed),"Parallel delivery interrupted.");
        CHECK(publish_parts(b,FFMIN(b->published+fresh.chunk,b->requested)));
    }
    return 0;
}
static int fresh_release(void){
    Block *b=&fresh.ring[fresh.released%fresh.depth];
    CHECK(publish_available(b,1));
    uint64_t t=fresh_clock();
    dispatch_semaphore_wait(b->done,DISPATCH_TIME_FOREVER);
    fresh.blocked+=fresh_clock()-t;
    fresh.released++;
    REQUIRE(fresh.queued_input>=b->stored,"Invalid compressed input accounting.");
    fresh.queued_input-=b->stored;
    CHECK(b->status);
    // This short diagnostic records the actual assignments for reproducible
    // quality checks. Longer jobs never retain an unbounded segment list.
    if(fresh.released<(int64_t)sizeof fresh.history)
        fresh.history[fresh.released-1]="0123456789ABCDEFGH"[b->worker-fresh.lane];
    if(!fresh.chunk)CHECK(publish_parts(b,b->requested));
    REQUIRE(b->published==b->requested,"Incomplete video publication.");
    block_clear(b);
    return 0;
}
static int fresh_dispatch(void){
    Block *b=&fresh.ring[fresh.dispatched%fresh.depth];
    if(!b->requested){block_clear(b);return 0;}
    for(int i=0;i<b->requested;i++)REQUIRE(b->selected[i],"Noncontiguous pictures inside a closed group.");
    b->stored=b->byte_count;
    fresh.queued_input+=b->stored;
    CHECK(fresh_queue(b));
    fresh.dispatched++;
    if(fresh.dispatched-fresh.released==fresh.depth)CHECK(fresh_release());
    else if(fresh.chunk)CHECK(publish_available(&fresh.ring[fresh.released%fresh.depth],0));
    return 0;
}
// AVCC payloads can carry a parameter set in-band. Repeated matching
// sets are common on exported footage, but a change would leave the
// independently running decoders configured for an earlier picture.
static int fresh_sample(const AVPacket *pkt,int key){
    size_t left=pkt->size;
    const uint8_t *p=pkt->data;
    if(fresh.prores){
        return key && left>=28 && AV_RB32(p)==left &&
            AV_RB32(p+4)==MKBETAG('i','c','p','f') && AV_RB16(p+8)>=20 &&
            AV_RB16(p+8)+8u<left && AV_RB16(p+16)==fresh.width && AV_RB16(p+18)==fresh.height &&
            (p[20]&0xcc)==0x80 && !(p[25]&15) && p[22]==1 && p[23]==1 && p[24]==1;
    }
    if(fresh.hevc)return fresh_hevc_sample(p,left,key,&fresh.hevc_config);
    int slice=0;
    while(left>=5){
        size_t n=AV_RB32(p);
        if(!n || n>left-4 || (p[4]&128))return 0;
        unsigned kind=p[4]&31;
        if(kind==7 || kind==8){
            if(!splice_match(&fresh.source_config,p+4,n))return 0;
        }else if(kind==1 || kind==5){
            if((kind==5)!=!!key)return 0;
            slice=1;
        }else if(kind!=6 && kind!=9 && kind!=10 && kind!=11 && kind!=12)return 0;
        p+=4+n;
        left-=4+n;
    }
    return !left && slice;
}
int32_t be_batch(int64_t source,int64_t frame,int32_t effect,int32_t key){
    REQUIRE(fresh.ready && !atomic_load(&fresh.failed) && !interrupted,"Cannot continue a parallel export.");
    REQUIRE(frame>=-1,"Invalid parallel time.");
    if(fresh.prores){
        // Each source picture is independent. Batch neighbouring pictures
        // without forcing a new H.264 IDR for every ProRes sample.
        Block *pending=&fresh.ring[fresh.dispatched%fresh.depth];
        if(pending->count && (pending->count>=30 || pending->byte_count+input->size>(48LL<<20) ||
           pending->source+pending->count!=source))CHECK(fresh_dispatch());
    }else if(key)CHECK(fresh_dispatch());
    Block *b=&fresh.ring[fresh.dispatched%fresh.depth];
    int64_t dts=av_rescale_q(input->dts,video->time_base,period);
    REQUIRE(source>=0 && source<video->nb_frames && effect>=0 && effect<=5 &&
            input->size>0 && input->size<=(32<<20) && dts>=-fresh.delay && dts<=source &&
            (fresh.delay || input->pts==input->dts) &&
            (key || !(input->flags&AV_PKT_FLAG_KEY)) && fresh_sample(input,key) &&
            !(input->flags&AV_PKT_FLAG_DISCARD) &&
            !av_packet_get_side_data(input,AV_PKT_DATA_NEW_EXTRADATA,NULL),
            "Parallel export requires closed, constant-format pictures.");
    if(!b->count){
        REQUIRE(key,"Missing an independent frame before the edit.");
        b->source=source;
        b->first_dts=dts;
        b->first=fresh.submitted;
    }
    REQUIRE(b->count<FRESH_GROUP && b->first_dts+b->count==dts &&
            source>=b->source && source-b->source<FRESH_GROUP && !b->present[source-b->source],
            "Unexpected source time or too long an interval between keyframes.");
    // The publisher tracks the original compressed bytes of dispatched
    // groups independently of a lane replacing input packets with output.
    // Large source groups share a fixed budget across the entire queue.
    REQUIRE(b->byte_count+input->size<=(256LL<<20),"Compressed source group exceeds 256 MiB.");
    while(fresh.queued_input+b->byte_count+input->size>(256LL<<20)){
        REQUIRE(fresh.released<fresh.dispatched,"Invalid compressed input budget.");
        CHECK(fresh_release());
    }
    b->stamp[b->count]=source;
    b->present[source-b->source]=1;
    b->want[b->count]=-1;
    if(frame>=0){
        int64_t offset=frame-b->first;
        REQUIRE(offset>=0 && offset<FRESH_GROUP && !b->selected[offset] &&
                (!b->requested || b->slice_start+offset==source),
                "Unexpected Blood output time.");
        b->slice_start=source-offset;
        b->selected[offset]=1;
        b->effect[offset]=effect;
        b->want[b->count]=(int)offset;
        b->requested++;
        fresh.submitted++;
    }
    AVPacket *saved=av_packet_alloc();
    REQUIRE(saved,"Cannot hold an input packet.");
    b->sample[b->count++]=saved;
    b->byte_count+=input->size;
    av_packet_move_ref(saved,input);
    return 0;
}
int32_t be_seal(void){
    REQUIRE(fresh.ready && !atomic_load(&fresh.failed) && !interrupted,"Cannot close this group.");
    return fresh_dispatch();
}
static int fresh_barrier(void){
    CHECK(be_seal());
    while(fresh.released<fresh.dispatched)CHECK(fresh_release());
    return 0;
}
static int fresh_finish(void){
    CHECK(fresh_barrier());
    if(fresh.released<(int64_t)sizeof fresh.history)
        fprintf(stderr,"Video groups: %s, queue limit %d.\n",fresh.history,fresh.depth);
    else fprintf(stderr,"Finished %lld independent groups, queue limit %d.\n",
                 (long long)fresh.released,fresh.depth);
    if(fresh.timing)fprintf(stderr,"Publisher: waiting %.3f s, writing %.3f s.\n",fresh.blocked*1e-9,fresh.mux*1e-9);
    for(int i=0;i<fresh.lanes;i++){
        Worker *w=&fresh.lane[i];
        if(!w->hardware)REQUIRE(!w->avc.ready && !x264_encoder_delayed_frames(w->avc.core),
                "Unaccounted buffered frame at the end of export.");
        fprintf(stderr,"Lane %d %s: %"PRId64" new frames, %"PRIu64" bytes.\n",
            i,w->hardware?"VideoToolbox":"CPU",w->frames,w->bytes);
        if(fresh.timing && i==1)fprintf(stderr,"CPU packet format %s.\n","avcc");
        if(fresh.timing)fprintf(stderr,"Work %d: active %.3f s, decode %.3f s, render %.3f s, compress %.3f s, pack %.3f s.\n",
            i,w->elapsed*1e-9,w->decode_ns*1e-9,w->effect_ns*1e-9,w->encode_ns*1e-9,w->convert_ns*1e-9);
    }
    REQUIRE(fresh.submitted==planned && compressed_frames==planned,"Not every video frame was freshly encoded.");
    return 0;
}
static void fresh_close(void){
    atomic_store(&fresh.failed,1);
    for(int i=0;i<fresh.sound_count;i++)av_packet_free(&fresh.sound[i]);
    while(fresh.released<fresh.dispatched){
        dispatch_semaphore_wait(fresh.ring[fresh.released%fresh.depth].done,DISPATCH_TIME_FOREVER);
        fresh.released++;
    }
    for(int j=0;j<FRESH_DEPTH;j++){
        Block *b=&fresh.ring[j];
        block_clear(b);
        if(b->note)dispatch_release(b->note);
        if(b->done)dispatch_release(b->done);
    }
    for(int i=0;i<fresh.lanes;i++){
        Worker *w=&fresh.lane[i];
        for(int j=0;j<4;j++)av_frame_free(&w->hold[j]);
        av_frame_free(&w->raw);
        av_packet_free(&w->packet);
        avc_close(&w->avc);
        apple_close(&w->stream);
        close_fast_state(&w->decoder);
        if(w->pool)CVPixelBufferPoolRelease(w->pool);
        if(w->queue)dispatch_release(w->queue);
    }
}
