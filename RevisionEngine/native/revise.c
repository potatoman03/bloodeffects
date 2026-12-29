/* Media bindings for the selective Blood scheduler. One job per process.
 * The only muxer allowed is MP4. MOV inputs must be self-contained files. */
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <signal.h>
#include <time.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <arm_neon.h>
#include <CoreVideo/CoreVideo.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include "splice.inc"

typedef struct {
    AVFormatContext *file;
    AVCodecContext *decoder;
    AVPacket *packet;
    AVFrame *picture;
    AVStream *video;
    struct stat identity;
    int flushed, keep;
    int64_t read;
} Replacement;

typedef struct {
    int64_t next;
    uint64_t pending;
} Presentation;

static struct {
    AVFormatContext *in, *out;
    AVCodecContext *decoder, *encoder;
    AVStream *video, *audio;
    AVPacket *packet,*encoded;
    AVFrame *decoded,*pixels;
    AVIOContext *io;
    CVPixelBufferPoolRef pool;
    CFDictionaryRef ceiling;
    struct SwsContext *convert;
    AVRational period;
    int64_t bitrate, total, at, written, replaced, padding, copied, groups, kept;
    SpliceConfig config;
    struct stat identity;
    int delay,flushed;
    int64_t prefix,group_changes;
    int64_t incoming,through;
    Presentation read_order,write_order;
    Replacement clip;
    char *temp, *final;
    int fd, staged, first, need_idr, progress;
} job = {.fd=-1};

static volatile sig_atomic_t cancelled;
static void stop_request(int sig) { (void)sig; cancelled=1; }
static int interrupt_job(void *ctx) { (void)ctx; return cancelled; }
static int reject(const char *text, int err) {
    fprintf(stderr,"blood-revise at frame %" PRId64 ": %s",job.at,text);
    if (err < 0) fprintf(stderr," (%s)",av_err2str(err));
    fputc('\n',stderr);
    return -1;
}
#define CHECK(call, msg) do { int r_=(call); if (r_<0) return reject(msg,r_); } while(0)
#define REQUIRE(cond, msg) do { if (!(cond)) return reject(msg,0); } while(0)

static int put_block(void *opaque, const uint8_t *data, int size) {
    (void)opaque;
    int done=0;
    while(done<size) {
        if (cancelled) return AVERROR_EXIT;
        ssize_t n=write(job.fd,data+done,(size_t)(size-done));
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return AVERROR(n<0?errno:EIO);
        done+=(int)n;
    }
    return done;
}

static int64_t seek_block(void *opaque,int64_t offset,int whence) {
    (void)opaque;
    if(whence==AVSEEK_SIZE) {
        struct stat info;
        return fstat(job.fd,&info)<0?AVERROR(errno):info.st_size;
    }
    int64_t n=lseek(job.fd,offset,whence&~AVSEEK_FORCE);
    return n<0?AVERROR(errno):n;
}

#include "local.inc"
#include "reorder_timing.inc"

static int same_file(const AVFormatContext *ctx,const struct stat *old){
    struct stat fresh;
    return ctx && ctx->url && !stat(ctx->url,&fresh) && same_master(old,&fresh);
}
#include "indexed.inc"

static int read_movie(AVFormatContext **ctx,const char *path,struct stat *known) {
    struct stat st;
    REQUIRE(path && *path && !strstr(path,"://") && stat(path,&st)==0 &&
            S_ISREG(st.st_mode),"Select an existing, local movie");
    *known=st;
    *ctx=avformat_alloc_context();
    REQUIRE(*ctx,"No memory for the demuxer");
    (*ctx)->interrupt_callback=(AVIOInterruptCB){interrupt_job,NULL};
    AVDictionary *opts=NULL;
    av_dict_set(&opts,"protocol_whitelist","file",0);
    av_dict_set(&opts,"enable_drefs","0",0);
    av_dict_set(&opts,"use_absolute_path","0",0);
    int rc=avformat_open_input(ctx,path,av_find_input_format("mov"),&opts);
    av_dict_free(&opts);
    CHECK(rc,"Could not read this MP4 or MOV");
    CHECK(avformat_find_stream_info(*ctx,NULL),"Could not identify the tracks");
    REQUIRE(same_file(*ctx,known),"Movie changed while reading its index");
    return 0;
}

static int known_transfer(enum AVColorTransferCharacteristic trc, enum AVColorPrimaries primaries) {
    return (trc==AVCOL_TRC_BT709 && primaries==AVCOL_PRI_BT709) ||
           (trc==AVCOL_TRC_UNSPECIFIED && primaries==AVCOL_PRI_UNSPECIFIED);
}

static int geometry_ok(const AVCodecParameters *p) {
    const AVPixFmtDescriptor *desc=av_pix_fmt_desc_get(p->format);
    return desc && !(desc->flags&(AV_PIX_FMT_FLAG_RGB|AV_PIX_FMT_FLAG_ALPHA)) &&
        p->width>=128 && p->height>=64 && p->width<=8192 && p->height<=8192 &&
        p->width%2==0 && p->height%2==0 &&
        (!p->sample_aspect_ratio.num || p->sample_aspect_ratio.num==p->sample_aspect_ratio.den) &&
        (p->field_order==AV_FIELD_PROGRESSIVE||p->field_order==AV_FIELD_UNKNOWN) &&
        p->color_range!=AVCOL_RANGE_JPEG && p->color_space==AVCOL_SPC_BT709 &&
        known_transfer(p->color_trc,p->color_primaries) &&
        !av_packet_side_data_get(p->coded_side_data,p->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
}

static int setup(const char *input,const char *output,uint64_t mbps) {
    av_log_set_level(AV_LOG_ERROR);
    signal(SIGTERM,stop_request);
    signal(SIGINT,stop_request);
    job.progress=getenv("BLOOD_PROGRESS")!=NULL;
    struct stat st;
    REQUIRE(!*output || (lstat(output,&st)<0 && errno==ENOENT),"Choose a new destination. Existing files are protected");
    REQUIRE(mbps>=1 && mbps<=250,"Bitrate out of range");
    job.bitrate=(int64_t)mbps*1000000;
    const char *preference=getenv("BLOOD_LOCAL_REVISION");
    struct stat known;
    int strict=*output && preference && !strcmp(preference,"required");
    int use_local=*output && preference && (strict || !strcmp(preference,"1")) && !lstat(input,&known) && S_ISREG(known.st_mode);
    REQUIRE(!strict || use_local,"The local layout requires a regular, directly selected master");
    if(read_movie(&job.in,input,&job.identity)<0) return -1;
    for(unsigned i=0;i<job.in->nb_streams;i++) {
        AVStream *s=job.in->streams[i];
        AVCodecParameters *p=s->codecpar;
        if(!job.video && p->codec_id==AV_CODEC_ID_H264 && p->codec_type==AVMEDIA_TYPE_VIDEO) job.video=s;
        else if(!job.audio && p->codec_id==AV_CODEC_ID_AAC && p->codec_type==AVMEDIA_TYPE_AUDIO) job.audio=s;
        else return reject("Requires one H.264 track and at most one AAC track",0);
    }
    REQUIRE(job.video && !job.in->nb_chapters, "This master must have one video track and no chapters");
    AVStream *v=job.video;
    AVCodecParameters *p=v->codecpar;
    REQUIRE(p->codec_tag==MKTAG('a','v','c','1') && (p->video_delay==0 || p->video_delay==2) &&
            p->format==AV_PIX_FMT_YUV420P && (p->profile==AV_PROFILE_H264_HIGH || p->profile==AV_PROFILE_H264_MAIN) &&
            geometry_ok(p) && p->extradata_size>0 &&
            splice_parse_avcc(p->extradata,p->extradata_size,&job.config)==0,
            "Use a compatible progressive H.264 High or Main, 8-bit Rec.709 master without rotation and with a supported frame order");
    REQUIRE(v->nb_frames>0 && v->nb_frames<=INT_MAX && !v->start_time &&
            v->avg_frame_rate.num>0 && v->avg_frame_rate.den>0 &&
            av_cmp_q(v->avg_frame_rate,(AVRational){240,1})<=0,
            "Missing frame count or invalid timebase");
    job.period=av_inv_q(v->avg_frame_rate);
    job.total=v->nb_frames;
    REQUIRE(av_compare_ts(v->duration,v->time_base,job.total,job.period)==0,
            "The master must have an exact constant frame rate");
    job.delay=p->video_delay;
    REQUIRE(!job.delay || index_grid(v),"This reordered H.264 master needs a regular two-frame decode lead and a complete sample table");
    if(!*output)return 0;
    job.packet=av_packet_alloc(); job.encoded=av_packet_alloc();
    job.decoded=av_frame_alloc(); job.pixels=av_frame_alloc();
    REQUIRE(job.packet && job.encoded && job.decoded && job.pixels,"Could not allocate work buffers");
    job.final=strdup(output);
    REQUIRE(job.final,"Cannot store the destination name");
    if(job.delay)return indexed_open(input,output,use_local,strict);
    if(use_local){
        if(local_setup(input,output,&known))return 0;
        REQUIRE(!strict,"Cannot use the requested local layout for this master or destination");
        REQUIRE(!cancelled,"Cancelled");
        fprintf(stderr,"Local revision not available. Writing a sequential MP4.\n");
    }
    REQUIRE(asprintf(&job.temp,"%s.blood-XXXXXX",output)>0,"Could not allocate the temporary name");
    job.fd=mkstemp(job.temp);
    if(job.fd<0) return reject("Could not create an output beside the destination",AVERROR(errno));
    job.staged=1;
    CHECK(avformat_alloc_output_context2(&job.out,NULL,"mp4",NULL),"Cannot initialize MP4");
    uint8_t *buf=av_malloc(262144);
    REQUIRE(buf,"No memory for I/O");
    job.io=avio_alloc_context(buf,262144,1,NULL,NULL,put_block,seek_block);
    if(!job.io){av_free(buf);return reject("Cannot allocate MP4 I/O",0);}
    job.out->pb=job.io;job.out->flags|=AVFMT_FLAG_CUSTOM_IO;
    job.out->max_interleave_delta=1000000;
    for(unsigned i=0;i<job.in->nb_streams;i++) {
        AVStream *src=job.in->streams[i],*dst=avformat_new_stream(job.out,NULL);
        REQUIRE(dst,"Cannot create MP4 track");
        CHECK(avcodec_parameters_copy(dst->codecpar,src->codecpar),"Cannot copy stream configuration");
        dst->time_base=src->time_base; dst->avg_frame_rate=src->avg_frame_rate;
        dst->sample_aspect_ratio=src->sample_aspect_ratio; dst->disposition=src->disposition;
        CHECK(av_dict_copy(&dst->metadata,src->metadata,0),"Cannot copy track metadata");
    }
    CHECK(avformat_write_header(job.out,NULL),"Cannot start MP4");
    job.need_idr=1;
    return 0;
}

uint64_t rv_open(const char *input, const char *output, uint64_t mbps) {
    return setup(input,output,mbps)<0?0:(uint64_t)job.total;
}
int32_t rv_delay(void) { return job.delay; }
uint64_t rv_after(uint64_t n) {
    if(job.delay){
        if(n>=(uint64_t)job.total)return (uint64_t)job.total;
        int64_t ts=av_rescale_q((int64_t)n-job.delay,job.period,job.video->time_base);
        int ix=av_index_search_timestamp(job.video,ts,0);
        return ix>=(int64_t)n && indexed_key(ix)?(uint64_t)ix:(uint64_t)job.total;
    }
    return (uint64_t)splice_next_sync(job.video,job.period,(int64_t)n,job.total);
}
uint64_t rv_before(uint64_t n) {
    if(job.delay){
        int64_t ts=av_rescale_q((int64_t)n-job.delay,job.period,job.video->time_base);
        int ix=av_index_search_timestamp(job.video,ts,AVSEEK_FLAG_BACKWARD);
        return ix>=0 && ix<=(int64_t)n && indexed_key(ix)?(uint64_t)ix:0;
    }
    AVStream *s=job.video;
    int64_t t=av_rescale_q((int64_t)n,job.period,s->time_base);
    int ix=av_index_search_timestamp(s,t,AVSEEK_FLAG_BACKWARD);
    if(ix<0) return 0;
    const AVIndexEntry *e=avformat_index_get_entry(s,ix);
    if(!e || !(e->flags&AVINDEX_KEYFRAME) || e->timestamp<0) return 0;
    int64_t frame=av_rescale_q(e->timestamp,s->time_base,job.period);
    return frame>=0 && frame<=(int64_t)n && !av_compare_ts(e->timestamp,s->time_base,frame,job.period)
        ?(uint64_t)frame:0;
}

static enum AVPixelFormat vt_format(AVCodecContext *c, const enum AVPixelFormat *choices) {
    (void)c;
    for (int i=0;choices[i]!=AV_PIX_FMT_NONE;i++)
        if (choices[i]==AV_PIX_FMT_VIDEOTOOLBOX) return choices[i];
    return choices[0];
}

static int open_decoder(AVCodecContext **ctx,AVStream *v) {
    const AVCodec *codec=avcodec_find_decoder(v->codecpar->codec_id);
    REQUIRE(codec,"Decoder unavailable");
    *ctx=avcodec_alloc_context3(codec);
    REQUIRE(*ctx,"Out of decoder memory");
    CHECK(avcodec_parameters_to_context(*ctx,v->codecpar),"Invalid decoder parameters");
    (*ctx)->pkt_timebase=v->time_base;
    if(v==job.video && !getenv("BLOOD_CPU_DECODE")) {
        if(av_hwdevice_ctx_create(&(*ctx)->hw_device_ctx,AV_HWDEVICE_TYPE_VIDEOTOOLBOX,NULL,NULL,0)==0)
            (*ctx)->get_format=vt_format;
    }
    (*ctx)->thread_count=2;
    (*ctx)->thread_type=FF_THREAD_SLICE;
    (*ctx)->err_recognition=AV_EF_EXPLODE;
    (*ctx)->max_pixels=8192*8192;
    CHECK(avcodec_open2(*ctx,codec,NULL),"Cannot start decoder");
    return 0;
}

static int begin_group(int decode_original) {
    REQUIRE(!job.decoder && !job.encoder,"A previous codec group is still open");
    if(local.active){
        int64_t pos=av_rescale_q(job.at,job.period,job.video->time_base);
        av_packet_unref(job.packet);
        CHECK(av_seek_frame(job.in,job.video->index,pos,AVSEEK_FLAG_BACKWARD),"Cannot reach the original dependency interval");
    }
    if(decode_original && open_decoder(&job.decoder,job.video)<0) return -1;
    AVCodecParameters *p=job.video->codecpar;
    const AVCodec *codec=avcodec_find_encoder_by_name("h264_videotoolbox");
    REQUIRE(codec,"VideoToolbox encoder unavailable");
    AVCodecContext *e=job.encoder=avcodec_alloc_context3(codec);
    REQUIRE(e,"Out of encoder memory");
    e->width=p->width;e->height=p->height;
    e->pix_fmt=AV_PIX_FMT_VIDEOTOOLBOX; e->sw_pix_fmt=AV_PIX_FMT_NV12;
    e->framerate=av_inv_q(job.period);e->time_base=job.period;
    e->color_range=p->color_range;e->colorspace=p->color_space;
    e->color_trc=p->color_trc;e->color_primaries=p->color_primaries;
    e->bit_rate=job.bitrate;e->profile=p->profile;
    e->max_b_frames=job.delay;e->gop_size=(int)av_rescale_q(2,(AVRational){1,1},job.period);
    if(e->gop_size<1)e->gop_size=1;
    e->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
    CHECK(av_opt_set(e->priv_data,"profile",p->profile==AV_PROFILE_H264_MAIN?"main":"high",0),"Cannot match H.264 profile");
    CHECK(av_opt_set(e->priv_data,"realtime","1",0),"Cannot select real-time encoder");
    CHECK(av_opt_set(e->priv_data,"prio_speed","1",0),"Cannot select encoder speed");
    CHECK(av_opt_set(e->priv_data,"allow_sw","0",0),"Cannot require hardware encoding");
    CHECK(avcodec_open2(e,codec,NULL),"Cannot start Apple hardware encoder");
    REQUIRE(splice_compatible(p,e,&job.config) && e->extradata[0]==0,
            "Different SPS/PPS. Create a compatible H.264 master or do a full encode");
    job.group_changes=job.replaced;
    job.first=1;job.need_idr=1;job.groups++;
    return 0;
}

int32_t rv_begin(uint64_t stop) {
    if(job.delay){
        REQUIRE(job.incoming==job.at && job.at==job.written && job.at<(int64_t)stop && stop<=(uint64_t)job.total &&
           indexed_key(job.at) && (stop==(uint64_t)job.total || indexed_key((int64_t)stop)) &&
           closed_window(&job.read_order,job.at) && closed_window(&job.write_order,job.at),
           "An edit crosses a reordered picture boundary");
        job.through=(int64_t)stop;
        job.flushed=0;
    }
    return begin_group(1);
}

static void clear_clip(void) {
    Replacement *c=&job.clip;
    avcodec_free_context(&c->decoder);
    av_frame_free(&c->picture);
    av_packet_free(&c->packet);
    avformat_close_input(&c->file);
    *c=(Replacement){0};
}

static int open_clip(const char *path, int64_t count, int allow_copy) {
    Replacement *c=&job.clip;
    if(read_movie(&c->file,path,&c->identity)<0)return -1;
    for(unsigned i=0;i<c->file->nb_streams;i++) {
        AVStream *s=c->file->streams[i];
        if(s->codecpar->codec_type!=AVMEDIA_TYPE_VIDEO)continue;
        REQUIRE(!c->video,"The replacement needs one video track");
        c->video=s;
    }
    REQUIRE(c->video,"No replacement video");
    AVCodecParameters *p=c->video->codecpar;
    REQUIRE(p->codec_id==AV_CODEC_ID_PRORES || p->codec_id==AV_CODEC_ID_H264 ||
            p->codec_id==AV_CODEC_ID_HEVC,"Choose ProRes 422, H.264 or HEVC replacement video");
    REQUIRE(p->color_trc==AVCOL_TRC_BT709 && job.video->codecpar->color_trc==AVCOL_TRC_BT709,
            "Inserts require BT.709 primaries and transfer tags on both files");
    REQUIRE(geometry_ok(p) &&
            p->width==job.video->codecpar->width && p->height==job.video->codecpar->height &&
            !av_cmp_q(c->video->avg_frame_rate,av_inv_q(job.period)) &&
            c->video->start_time==0 && c->video->nb_frames==count,
            "Replacement must be opaque Rec.709 with matching resolution, frame rate and exact length");
    c->packet=av_packet_alloc();
    REQUIRE(c->packet,"Cannot allocate the replacement packet");
    const AVCodecParameters *m=job.video->codecpar;
    // A single avc1 description applies to all samples in the export. Keep
    // only a fully matching access-unit format, including the actual SPS/PPS.
    if(allow_copy && p->codec_id==AV_CODEC_ID_H264 && p->codec_tag==m->codec_tag &&
       !p->video_delay && p->format==m->format && p->color_range==m->color_range &&
       p->profile==m->profile && p->extradata && p->extradata_size==m->extradata_size &&
       !memcmp(p->extradata,m->extradata,(size_t)p->extradata_size) &&
       av_compare_ts(c->video->duration,c->video->time_base,count,job.period)==0){
        c->keep=1;
        return 0;
    }
    c->picture=av_frame_alloc();
    REQUIRE(c->picture,"Cannot allocate replacement buffers");
    return open_decoder(&c->decoder,c->video);
}

static int next_clip(void) {
    Replacement *c=&job.clip;
    while(!cancelled) {
        int r=avcodec_receive_frame(c->decoder,c->picture);
        if(r==0) {
            REQUIRE(c->picture->best_effort_timestamp!=AV_NOPTS_VALUE &&
                    !av_compare_ts(c->picture->best_effort_timestamp,c->video->time_base,c->read,job.period),
                    "Replacement has irregular timing");
            c->read++;
            return 1;
        }
        if(r==AVERROR_EOF)return 0;
        if(r!=AVERROR(EAGAIN)||c->flushed)return reject("Replacement decode failed",r);
        do {
            av_packet_unref(c->packet);
            r=av_read_frame(c->file,c->packet);
        } while(r==0 && c->packet->stream_index!=c->video->index && !cancelled);
        if(r==AVERROR_EOF) c->flushed=1;
        else CHECK(r,"Replacement read error");
        CHECK(avcodec_send_packet(c->decoder,c->flushed?NULL:c->packet),"Cannot decode the replacement");
        av_packet_unref(c->packet);
    }
    return reject("Cancelled",AVERROR_EXIT);
}

static uint8x16_t reverse16(uint8x16_t pixels,int pair) {
    uint8x16_t v=pair?vreinterpretq_u8_u16(vrev64q_u16(vreinterpretq_u16_u8(pixels))):vrev64q_u8(pixels);
    return vextq_u8(v,v,8);
}
static void mirror_row(uint8_t *p,int n,int step) {
    int l=0,r=n;
    while(r-l>=32) {
        uint8x16_t left=vld1q_u8(p+l),right=vld1q_u8(p+r-16);
        vst1q_u8(p+l,reverse16(right,step==2));
        vst1q_u8(p+r-16,reverse16(left,step==2));
        l+=16;r-=16;
    }
    while(l+step<r) {
        r-=step;
        for(int j=0;j<step;j++){uint8_t t=p[l+j];p[l+j]=p[r+j];p[r+j]=t;}
        l+=step;
    }
}

// Use one pool shared between adjacent edits. The allocation threshold protects
// against a slow hardware compressor retaining a long queue of UHD surfaces.
static void release_surface(void *opaque,uint8_t *data) {
    (void)opaque;
    CVPixelBufferRelease((CVPixelBufferRef)data);
}
static int new_pool(void) {
    if(job.pool)return 0;
    int w=job.encoder->width,h=job.encoder->height,limit=job.delay?8:3;
    int format=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    const void *keys[]={kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferWidthKey,
                        kCVPixelBufferHeightKey,kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[]={
        CFNumberCreate(NULL,kCFNumberIntType,&format),
        CFNumberCreate(NULL,kCFNumberIntType,&w), CFNumberCreate(NULL,kCFNumberIntType,&h),
        CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks)};
    CFDictionaryRef options=CFDictionaryCreate(NULL,keys,values,4,
        &kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    for(int i=0;i<4;i++)CFRelease(values[i]);
    CVReturn r=CVPixelBufferPoolCreate(NULL,NULL,options,&job.pool);
    CFRelease(options);
    REQUIRE(r==kCVReturnSuccess,"Cannot create surface pool");
    const void *key=kCVPixelBufferPoolAllocationThresholdKey;
    const void *val=CFNumberCreate(NULL,kCFNumberIntType,&limit);
    job.ceiling=CFDictionaryCreate(NULL,&key,&val,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    CFRelease(val);
    return 0;
}
static void stamp(AVFrame *f) {
    f->pts=job.at;f->time_base=job.period;f->duration=1;
    f->pict_type=AV_PICTURE_TYPE_NONE;
    f->color_range=job.encoder->color_range;f->colorspace=job.encoder->colorspace;
    f->color_trc=job.encoder->color_trc;f->color_primaries=job.encoder->color_primaries;
}
static int copy_surface(CVPixelBufferRef input,uint8_t **dst,int *stride,int w,int h,int op) {
    REQUIRE(input && CVPixelBufferGetPixelFormatType(input)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
            CVPixelBufferGetWidth(input)>=(size_t)w && CVPixelBufferGetHeight(input)>=(size_t)h &&
            CVPixelBufferGetPlaneCount(input)==2,"Expected a limited-range NV12 surface");
    REQUIRE(CVPixelBufferLockBaseAddress(input,kCVPixelBufferLock_ReadOnly)==0,"Cannot read the decoded surface");
    for(int plane=0;plane<2;plane++) {
        const uint8_t *src=CVPixelBufferGetBaseAddressOfPlane(input,plane);
        size_t pitch=CVPixelBufferGetBytesPerRowOfPlane(input,plane);
        if(op==2 && plane==1)continue;
        for(int y=0;y<(h>>plane);y++)memcpy(dst[plane]+y*stride[plane],src+y*pitch,w);
    }
    CVPixelBufferUnlockBaseAddress(input,kCVPixelBufferLock_ReadOnly);
    return 0;
}
static int drain(int);
static int render_frame(const AVFrame *from,int mode) {
    int w=job.encoder->width,h=job.encoder->height;
    REQUIRE(from->width==w && from->height==h && !(from->flags&AV_FRAME_FLAG_CORRUPT)
            && !(from->flags&AV_FRAME_FLAG_INTERLACED) && from->color_range!=AVCOL_RANGE_JPEG
            && from->colorspace==AVCOL_SPC_BT709 && from->color_trc==job.encoder->color_trc &&
            from->color_primaries==job.encoder->color_primaries,"Unsupported frame or color change");
    AVFrame *f=job.pixels;
    av_frame_unref(f);
    if (mode==1 && from->format==AV_PIX_FMT_VIDEOTOOLBOX) {
        CHECK(av_frame_ref(f,from),"Could not share the decoded frame");
        stamp(f);return 0;
    }
    if(new_pool()<0)return -1;
    CVPixelBufferRef output=NULL;
    uint64_t deadline=clock_gettime_nsec_np(CLOCK_MONOTONIC)+3000000000ULL;
    // VideoToolbox releases the input asynchronously. Keep the queue bounded
    // even when the processor outruns the compression engine.
    while (!cancelled) {
        CVReturn r=CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL,job.pool,job.ceiling,&output);
        if (r==kCVReturnSuccess && output)break;
        REQUIRE(r==kCVReturnWouldExceedAllocationThreshold,"Could not allocate a render surface");
        REQUIRE(clock_gettime_nsec_np(CLOCK_MONOTONIC)<deadline,"Timed out waiting for a free surface");
        if(drain(0)<0)return -1;
        struct timespec pause={0,500000};
        nanosleep(&pause,NULL);
    }
    REQUIRE(output,"Cancelled");
    f->width=w;f->height=h;f->format=AV_PIX_FMT_VIDEOTOOLBOX;
    f->data[3]=(uint8_t*)output;
    f->buf[0]=av_buffer_create((uint8_t*)output,1,release_surface,NULL,AV_BUFFER_FLAG_READONLY);
    if(!f->buf[0]){
        CVPixelBufferRelease(output);
        return reject("Cannot retain the surface",0);
    }
    stamp(f);
    if(job.encoder->color_primaries==AVCOL_PRI_BT709)CVBufferSetAttachment(output,kCVImageBufferColorPrimariesKey,kCVImageBufferColorPrimaries_ITU_R_709_2,kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(output,kCVImageBufferYCbCrMatrixKey,kCVImageBufferYCbCrMatrix_ITU_R_709_2,kCVAttachmentMode_ShouldPropagate);
    if(job.encoder->color_trc==AVCOL_TRC_BT709)CVBufferSetAttachment(output,kCVImageBufferTransferFunctionKey,kCVImageBufferTransferFunction_ITU_R_709_2,kCVAttachmentMode_ShouldPropagate);
    REQUIRE(CVPixelBufferLockBaseAddress(output,0)==0,"Cannot lock the render surface");
    uint8_t *data[4]={CVPixelBufferGetBaseAddressOfPlane(output,0),CVPixelBufferGetBaseAddressOfPlane(output,1),NULL,NULL};
    int stride[4]={(int)CVPixelBufferGetBytesPerRowOfPlane(output,0),(int)CVPixelBufferGetBytesPerRowOfPlane(output,1),0,0};
    int rc=0;
    if(from->format==AV_PIX_FMT_VIDEOTOOLBOX) {
        rc=copy_surface((CVPixelBufferRef)from->data[3],data,stride,w,h,mode);
    } else {
        job.convert=sws_getCachedContext(job.convert,w,h,from->format,w,h,AV_PIX_FMT_NV12,
                                         SWS_BILINEAR|SWS_ACCURATE_RND,NULL,NULL,NULL);
        if(!job.convert || sws_scale(job.convert,(const uint8_t *const*)from->data,from->linesize,
                                     0,h,data,stride)!=h)rc=reject("Pixel conversion failed",0);
    }
    if(!rc && mode==2) {
        for(int y=0;y<h/2;y++)memset(data[1]+y*stride[1],128,w);
    } else if(!rc && mode==3) {
        for(int i=0;i<2;i++)for(int y=0;y<(h>>i);y++)mirror_row(data[i]+y*stride[i],w,i+1);
    } else if(!rc && mode==4) {
        int bar=((h-w*5/12)/2)&~1;
        if(bar<=0)rc=reject("Frame is already as wide as the 2.40:1 matte",0);
        for(int i=0;i<2 && !rc;i++) for(int y=0;y<(bar>>i);y++) {
            memset(data[i]+y*stride[i],i?128:16,w);
            memset(data[i]+((h>>i)-1-y)*stride[i],i?128:16,w);
        }
    }
    CVPixelBufferUnlockBaseAddress(output,0);
    return rc;
}

static int mux(AVPacket *p,AVRational tb) {
    if(job.delay)return indexed_video(p,tb);
    if(local.active){
        REQUIRE(p->stream_index==job.video->index && !av_cmp_q(tb,job.period),"Expected a single revised video sample");
        return local_replace(p);
    }
    AVStream *out=job.out->streams[p->stream_index];
    av_packet_rescale_ts(p,tb,out->time_base);
    p->pos=-1;
    CHECK(av_interleaved_write_frame(job.out,p),"MP4 write failed");
    return 0;
}

static int drain(int last) {
    while(!cancelled) {
        AVPacket *p=job.encoded;
        int r=avcodec_receive_packet(job.encoder,p);
        if (r==AVERROR(EAGAIN) && !last)return 0;
        if (r==AVERROR_EOF && last)return 0;
        CHECK(r,"Cannot read the compressed picture");
        if(job.delay){
            // The VideoToolbox wrapper may choose a one-frame DTS offset for
            // a two-frame reorder. Use the original decode grid throughout.
            REQUIRE(job.written<job.through && p->pts!=AV_NOPTS_VALUE &&
                accept_picture(&job.write_order,p->pts,job.written-job.delay,job.through,!!(p->flags&AV_PKT_FLAG_KEY)),
                "Unexpected hardware picture order or incomplete group");
            p->dts=job.written-job.delay;
        }else REQUIRE(p->pts==job.written && p->dts==job.written,"Hardware picture timing changed");
        CHECK(splice_pack(p,&job.config,job.first,job.delay),"Incompatible encoded picture or missing IDR");
        p->stream_index=job.video->index;
        p->duration=1;
        job.first=0;
        job.written++;
        if(mux(p,job.period)<0)return -1;
    }
    return reject("Cancelled",AVERROR_EXIT);
}

static int source_idr(const AVPacket *pkt) {
    if(!(pkt->flags&AV_PKT_FLAG_KEY))return 0;
    size_t n=pkt->size;
    const uint8_t *p=pkt->data;
    int idr=0;
    while(n>=5) {
        size_t k=AV_RB32(p);
        if(!k || k>n-4)return 0;
        unsigned type=p[4]&31;
        if(type==5)idr=1;
        if(type==1 || ((type==7||type==8)&&!splice_match(&job.config,p+4,k)))return 0;
        n-=k+4;p+=k+4;
    }
    return !n && idr;
}

// Inspect every length-prefixed access unit. A second decoder configuration
// and incomplete or ambiguous samples are unsafe to
// publish under the original movie's avc1 sample description.
static int check_insert(const AVPacket *pkt,int first){
    if(!pkt || pkt->size<5 || !pkt->data ||
       (pkt->flags&(AV_PKT_FLAG_CORRUPT|AV_PKT_FLAG_DISCARD)) ||
       av_packet_get_side_data(pkt,AV_PKT_DATA_NEW_EXTRADATA,NULL))return 0;
    const uint8_t *p=pkt->data;
    size_t n=(size_t)pkt->size;
    int idr=0,other=0;
    while(n>=5){
        uint32_t k=AV_RB32(p);
        if(!k || k>n-4 || (p[4]&0x80))return 0;
        unsigned type=p[4]&31;
        if(type==5)idr=1;
        else if(type==1)other=1;
        else if(type==7 || type==8){
            if(!splice_match(&job.config,p+4,k))return 0;
        }else if(type!=6 && type!=9 && type!=12)return 0;
        p+=4+k;
        n-=4+k;
    }
    return !n && idr!=other && idr==!!(pkt->flags&AV_PKT_FLAG_KEY) && (!first || idr);
}

static int copy_insert(int finishing){
    Replacement *c=&job.clip;
    AVPacket *p=c->packet;
    AVStream *v=c->video;
    for(;;){
        if(cancelled)return reject("Cancelled",AVERROR_EXIT);
        av_packet_unref(p);
        int r=av_read_frame(c->file,p);
        if(r==AVERROR_EOF && finishing)return 0;
        CHECK(r,"Incomplete replacement movie");
        if(p->stream_index==v->index)break;
    }
    REQUIRE(!finishing && job.written==job.at,"Unexpected replacement picture");
    REQUIRE(p->pts!=AV_NOPTS_VALUE && p->pts==p->dts &&
            !av_compare_ts(p->pts,v->time_base,c->read,job.period) &&
            !av_compare_ts(p->duration,v->time_base,1,job.period) &&
            check_insert(p,c->read==0),
            "Incompatible insert sample. Turn off insert reuse or choose another clip");
    p->stream_index=job.video->index;
    p->pts=p->dts=job.at;
    p->duration=1;
    if(mux(p,job.period)<0)return -1;
    c->read++;
    job.replaced++;
    job.kept++;
    job.written++;
    return 0;
}

static int draw(int mode){
    const AVFrame *picture=job.decoded;
    if(mode==5) {
        int next=next_clip();
        if(next<0)return -1;
        REQUIRE(next==1,"Replacement ended early");
        picture=job.clip.picture;
    }
    if(render_frame(picture,mode)<0)return -1;
    if(mode==5)av_frame_unref(job.clip.picture);
    CHECK(avcodec_send_frame(job.encoder,job.pixels),"Hardware encoder refused a frame");
    if(mode==1){
        job.padding++;
        if(job.delay && job.group_changes==job.replaced)job.prefix++;
    }else job.replaced++;
    if(drain(0)<0)return -1;
    return 0;
}
#include "indexed_skip.inc"
#include "reorder.inc"

static int next_packet(int mode) {
    AVPacket *p=job.packet;
    int r=av_read_frame(job.in,p);
    if(r==AVERROR_EOF && mode==-1)return 1;
    CHECK(r,"Could not read a complete master");
    REQUIRE(!(p->flags&AV_PKT_FLAG_CORRUPT) && !av_packet_get_side_data(p,AV_PKT_DATA_NEW_EXTRADATA,NULL),
            "Damaged packet or changing stream configuration");
    if(job.audio && p->stream_index==job.audio->index){
        if(local.active){av_packet_unref(p);return 0;}
        return mux(p,job.audio->time_base);
    }
    AVStream *s=job.video;
    REQUIRE(p->stream_index==s->index && mode>=0 && p->size>0 && p->pts==p->dts &&
            p->pts!=AV_NOPTS_VALUE && av_compare_ts(p->pts,s->time_base,job.at,job.period)==0 &&
            av_compare_ts(p->duration,s->time_base,1,job.period)==0,
            "Expected one constant-rate video sample without reordering");
    if(job.need_idr || (p->flags&AV_PKT_FLAG_KEY)) {
        REQUIRE(source_idr(p),"Cut requires an independently decodable IDR picture");
        job.need_idr=0;
    }
    if(job.decoder) {
        CHECK(avcodec_send_packet(job.decoder,p),"Could not decode source");
        CHECK(avcodec_receive_frame(job.decoder,job.decoded),"Source needs a reordering decoder");
        REQUIRE(job.decoded->best_effort_timestamp==p->pts,"Unexpected decoder delay");
    }
    if(mode==8){
        REQUIRE(job.clip.keep && !job.decoder && !job.encoder,"Unexpected compressed insert");
        av_packet_unref(p);
        if(copy_insert(0)<0)return -1;
    }else if(mode==0) {
        REQUIRE(job.written==job.at,"Source packet would overtake a rendered frame");
        if(local.active)av_packet_unref(p);
        else if(mux(p,s->time_base)<0)return -1;
        job.written++;job.copied++;
    } else {
        REQUIRE((job.decoder || mode==5) && job.encoder,"Cannot draw outside a codec group");
        av_packet_unref(p);
        if(draw(mode)<0)return -1;
    }
    av_frame_unref(job.decoded);
    job.at++;
    if(job.progress && (job.at%30==0 || job.at==job.total))
        fprintf(stderr,"progress %" PRId64 " %" PRId64 "\n",job.at,job.total);
    return 0;
}

// A copied run after a changed GOP must begin with an actual IDR even
// when the master index describes the packet as a sync sample.
static int local_skip(int64_t stop) {
    REQUIRE(job.written==job.at && job.at<stop && !job.encoder,"Invalid unchanged range");
    if(job.need_idr){
        AVPacket *p=job.packet;
        av_packet_unref(p);
        uint32_t n=local_size(job.at);
        REQUIRE(local.keys[job.at] && n>0 && n<=(32u<<20),"Unsafe return to the master");
        CHECK(av_new_packet(p,(int)n),"Cannot inspect the next independent frame");
        p->flags=AV_PKT_FLAG_KEY;
        REQUIRE(read_at(job.fd,p->data,n,local_offset(job.at)) && source_idr(p),"The next shot is missing its IDR");
        av_packet_unref(p);
        job.need_idr=0;
    }
    job.copied+=stop-job.at;
    job.at=job.written=stop;
    if(job.progress)fprintf(stderr,"progress %"PRId64" %"PRId64"\n",job.at,job.total);
    return 0;
}

int32_t rv_end(void);
int32_t rv_feed(uint64_t until,uint64_t action,const char *path) {
    REQUIRE(until<=(uint64_t)job.total && until>(uint64_t)job.at && (action<=5 || action==8),"Invalid interval");
    REQUIRE(!job.delay || action<=5,"A reordered master requires a rendered insert");
    if(indexed.local && action==0)return indexed_skip((int64_t)until);
    if(local.active && action==0 && !job.decoder)return local_skip((int64_t)until);
    const int isolated=action==8;
    if(isolated)REQUIRE(!job.decoder && !job.encoder && job.at==job.written,"Invalid isolated group");
    if(action==5 || isolated){
        if(open_clip(path,(int64_t)until-job.at,isolated)<0)return -1;
        if(isolated && !job.clip.keep){
            // An incompatible insert needs encoding. No source decoder or
            // reference frames are needed for this complete replacement.
            if(begin_group(0)<0)return -1;
            action=5;
        }
    }
    while(job.at<(int64_t)until) {
        if(cancelled)return reject("Cancelled",AVERROR_EXIT);
        if(local.active && action==8){
            if(copy_insert(0)<0)return -1;
            job.at++;
            if(job.progress && (job.at%30==0 || job.at==job.total))
                fprintf(stderr,"progress %"PRId64" %"PRId64"\n",job.at,job.total);
        }else if(job.delay){
            if(reordered_picture((int)action,(int64_t)until)<0)return -1;
        }else if(next_packet((int)action)<0)return -1;
    }
    if(action==8 || action==5)REQUIRE(same_file(job.clip.file,&job.clip.identity),"Insert changed during export");
    if(action==8){
        if(copy_insert(1)<0)return -1;
        job.need_idr=1;
        clear_clip();
    }else if(action==5) {
        REQUIRE(next_clip()==0,"Replacement has unexpected extra pictures or failed to flush");
        clear_clip();
        if(isolated && rv_end()<0)return -1;
    }
    return 0;
}

int32_t rv_end(void) {
    REQUIRE(job.encoder,"No open codec group");
    if(job.delay && finish_reordered_group()<0)return -1;
    CHECK(avcodec_send_frame(job.encoder,NULL),"Cannot drain encoder");
    if(drain(1)<0)return -1;
    REQUIRE(job.written==job.at && (!job.delay || closed_window(&job.write_order,job.at)),"Encoder omitted a frame");
    avcodec_free_context(&job.encoder);
    avcodec_free_context(&job.decoder);
    job.need_idr=1;
    return 0;
}

int32_t rv_finish(void) {
    REQUIRE(!job.delay || (job.incoming==job.total && closed_window(&job.read_order,job.total) &&
            closed_window(&job.write_order,job.total)),"Incomplete reordered output");
    REQUIRE(job.at==job.total && job.written==job.total && !job.encoder &&
            job.replaced+job.padding+job.copied==job.total,"Incomplete revision");
    if(job.delay){
        if(indexed_finish()<0)return -1;
    }else if(local.active){
        if(local_commit()<0)return -1;
    }else{
        int r=0;
        while(!cancelled && r==0)r=next_packet(-1);
        if(r<0)return -1;
        REQUIRE(!cancelled,"Cancelled");
        CHECK(av_write_trailer(job.out),"Could not finalize MP4");
        avio_flush(job.io);
        CHECK(job.io->error,"File output error");
    }
    int fd=job.fd;job.fd=-1;
    if(close(fd)) return reject("Could not close MP4",AVERROR(errno));
    REQUIRE(!cancelled,"Cancelled");
    REQUIRE(same_file(job.in,&job.identity),"Master changed during export");
    if(renamex_np(job.temp,job.final,RENAME_EXCL)<0)
        return reject("Destination appeared during export or cannot be saved",AVERROR(errno));
    job.staged=0;
    if(job.progress)fprintf(stderr,"frames %"PRId64" %"PRId64" %"PRId64" %s\n",
                            job.copied+job.kept,job.replaced+job.padding-job.kept,job.padding,(local.active || indexed.local)?"patch":"mp4");
    fprintf(stdout,"{\"frames\":%" PRId64 ",\"copied\":%" PRId64
            ",\"changed\":%" PRId64 ",\"dependency_tail\":%" PRId64
            ",\"codec_groups\":%" PRId64,
            job.total,job.copied,job.replaced,job.padding,job.groups);
    if(local.active)fprintf(stdout,",\"layout\":\"patch\",\"payload_written\":%"PRIu64",\"cleared\":%"PRIu64,local.changed,local.cleared);
    if(job.delay)fprintf(stdout,",\"decode_lead\":%d,\"dependency_prefix\":%"PRId64,job.delay,job.prefix);
    if(indexed.local)fprintf(stdout,",\"layout\":\"patch\",\"payload_written\":%"PRIu64",\"cleared\":%"PRIu64,indexed.changed,indexed.cleared);
    if(job.delay && job.audio)fprintf(stdout,",\"stored_audio_packets\":%u",indexed.audio_samples);
    if(job.kept)fprintf(stdout,",\"insert_packets\":%"PRId64,job.kept);
    fputs("}\n",stdout);
    return 0;
}

void rv_close(void) {
    clear_clip();
    avcodec_free_context(&job.encoder);avcodec_free_context(&job.decoder);
    sws_freeContext(job.convert);
    av_frame_free(&job.pixels);av_frame_free(&job.decoded);
    if(job.pool)CVPixelBufferPoolRelease(job.pool);
    if(job.ceiling)CFRelease(job.ceiling);
    av_packet_free(&job.encoded);av_packet_free(&job.packet);
    avformat_close_input(&job.in);
    if(job.out) job.out->pb=NULL;
    avformat_free_context(job.out);
    if(job.io)av_freep(&job.io->buffer);
    avio_context_free(&job.io);
    if(job.fd>=0)close(job.fd);
    if(job.staged && job.temp)unlink(job.temp);
    free(job.temp);free(job.final);
    finish_local();
    indexed_free();
}


int32_t rv_inspect(const char *input,uint64_t mbps) {
    if(setup(input,"",mbps?mbps:24)<0)return -1;
    AVCodecParameters *p=job.video->codecpar;
    // VideoToolbox chooses an AVC level using the bitrate as well as the
    // picture size. Test the requested target, or start near the source.
    if(!mbps && p->bit_rate>=1 && p->bit_rate<=250000000)
        job.bitrate=FFMAX(INT64_C(1),(p->bit_rate+499999)/1000000)*1000000;
    if(job.delay)REQUIRE(indexed_metadata(input) && indexed_extents(0),
        "Unsupported or inconsistent reordered MP4 sample layout. Use a full export");
    if(begin_group(1)<0)return -1;
    fprintf(stdout,"{\"width\":%d,\"height\":%d,\"frames\":%" PRId64
            ",\"fps_num\":%d,\"fps_den\":%d,\"tagged_709\":%s,\"audio\":%s,\"decode_lead\":%d,\"target_mbps\":%"PRId64"}\n",
            p->width,p->height,job.total,job.period.den,job.period.num,
            p->color_primaries==AVCOL_PRI_BT709?"true":"false",job.audio?"true":"false",job.delay,job.bitrate/1000000);
    return 0;
}
