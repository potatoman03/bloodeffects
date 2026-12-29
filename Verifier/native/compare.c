// Read-only paired decoder for the Blood comparison tool. Both presentation
// timelines must be complete before the caller can receive any verdict.
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersrc.h>
#include <libavfilter/buffersink.h>
#include <libavutil/avutil.h>
#include <libavutil/pixdesc.h>
#include <arm_neon.h>
#include <Accelerate/Accelerate.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <locale.h>

#define NEED(cond,...) do{ if(!(cond)){ fprintf(stderr,__VA_ARGS__); fputc('\n',stderr); return -1; } }while(0)
#define CALL(expr) do{ int r_=(expr); if(r_<0){ if(r_!= -1)fprintf(stderr,"%s failed (%s).\n",#expr,av_err2str(r_)); return -1;} }while(0)
static volatile sig_atomic_t stopping;
static void cancel_read(int sig){(void)sig;stopping=1;}
static int stopped(void *unused){(void)unused;return stopping!=0;}
static const char *yes(int truth){return truth?"true":"false";}

typedef struct {
    char *path;
    struct stat identity;
    AVFormatContext *format;
    AVStream *track;
    AVCodecContext *decoder;
    AVFrame *frame;
    AVPacket *packet;
    int drained;
    int sound_count,rate,channels,standard_layout,whole_samples;
    enum AVCodecID sound_codec;
    int64_t audio_length,audio_start;
    int64_t decoded;
    int position;
} Input;
static Input source[2];

static int unchanged(Input *p){
    struct stat st;
    return !stat(p->path,&st) && st.st_dev==p->identity.st_dev && st.st_ino==p->identity.st_ino &&
        st.st_size==p->identity.st_size && st.st_mtimespec.tv_sec==p->identity.st_mtimespec.tv_sec &&
        st.st_mtimespec.tv_nsec==p->identity.st_mtimespec.tv_nsec;
}
static void end_track(Input *p){
    av_packet_free(&p->packet);
    av_frame_free(&p->frame);
    avcodec_free_context(&p->decoder);
    avformat_close_input(&p->format);
    p->track=NULL;p->drained=0;p->decoded=0;p->position=0;
}
static int open_track(Input *p,int sound){
    NEED(unchanged(p),"A comparison input changed.");
    p->format=avformat_alloc_context();
    NEED(p->format,"Could not allocate the movie reader.");
    p->format->interrupt_callback=(AVIOInterruptCB){stopped,NULL};
    AVDictionary *opt=NULL;
    av_dict_set(&opt,"protocol_whitelist","file",0);
    av_dict_set(&opt,"enable_drefs","0",0);
    int rc=avformat_open_input(&p->format,p->path,av_find_input_format("mov"),&opt);
    av_dict_free(&opt);
    CALL(rc);
    // AVAssetWriter can interleave about a second of AAC before any video.
    // Allow the demuxer to see the first picture and its parameter sets.
    p->format->max_analyze_duration=5*AV_TIME_BASE;
    p->format->probesize=8*1024*1024;
    CALL(avformat_find_stream_info(p->format,NULL));
    p->sound_count=0;p->whole_samples=0;p->standard_layout=0;
    int videos=0;
    for(unsigned i=0;i<p->format->nb_streams;i++){
        AVStream *s=p->format->streams[i];
        AVCodecParameters *k=s->codecpar;
        if(k->codec_type==AVMEDIA_TYPE_VIDEO){
            NEED(!(s->disposition&AV_DISPOSITION_ATTACHED_PIC),"Attached pictures are unsupported.");
            videos++;
            if(!sound)p->track=s;
        }else if(k->codec_type==AVMEDIA_TYPE_AUDIO){
            p->sound_count++;
            p->channels=k->ch_layout.nb_channels;p->rate=k->sample_rate;
            p->sound_codec=k->codec_id;
            const AVChannelLayout mono=AV_CHANNEL_LAYOUT_MONO,stereo=AV_CHANNEL_LAYOUT_STEREO;
            p->standard_layout=av_channel_layout_compare(&mono,&k->ch_layout)==0 ||
                               av_channel_layout_compare(&stereo,&k->ch_layout)==0;
            if(sound)p->track=s;
            if(p->rate>0){
                AVRational sample={1,p->rate};
                p->audio_length=s->duration>0?av_rescale_q(s->duration,s->time_base,sample):-1;
                p->audio_start=s->start_time==AV_NOPTS_VALUE?AV_NOPTS_VALUE:av_rescale_q(s->start_time,s->time_base,sample);
                p->whole_samples=p->audio_start!=AV_NOPTS_VALUE && p->audio_length>0 &&
                    p->audio_start>=-INT64_MAX/4 && p->audio_start<=INT64_MAX/4 && p->audio_length<=INT64_MAX/4 &&
                    !av_compare_ts(s->start_time,s->time_base,p->audio_start,sample) &&
                    !av_compare_ts(s->duration,s->time_base,p->audio_length,sample);
            }
        }
    }
    NEED(videos==1 && p->track,"Compare one video track at a time.");
    AVCodecParameters *k=p->track->codecpar;
    if(!sound){
        NEED((k->codec_id==AV_CODEC_ID_H264 || k->codec_id==AV_CODEC_ID_HEVC) &&
             k->format==AV_PIX_FMT_YUV420P && k->width>=16 && k->height>=16 &&
             k->width<=8192 && k->height<=8192 && !((k->width|k->height)&1),
             "Compare progressive 8-bit 4:2:0 H.264 or HEVC MOV or MP4 files.");
        NEED(!av_packet_side_data_get(k->coded_side_data,k->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX),
             "Compare exports with rotation baked into the pictures.");
        NEED(k->field_order==AV_FIELD_PROGRESSIVE || k->field_order==AV_FIELD_UNKNOWN,
             "Interlaced video is unsupported.");
        NEED(k->color_trc!=AVCOL_TRC_SMPTE2084 && k->color_trc!=AVCOL_TRC_ARIB_STD_B67,
             "This comparison is for SDR exports.");
    }
    const AVCodec *codec=avcodec_find_decoder(k->codec_id);
    NEED(codec,"No decoder for this media.");
    p->decoder=avcodec_alloc_context3(codec);p->frame=av_frame_alloc();p->packet=av_packet_alloc();
    NEED(p->decoder && p->frame && p->packet,"Could not allocate decoder state.");
    CALL(avcodec_parameters_to_context(p->decoder,k));
    p->decoder->pkt_timebase=p->track->time_base;
    p->decoder->thread_count=sound?1:4;
    p->decoder->max_pixels=8192*8192;
    p->decoder->err_recognition=AV_EF_CRCCHECK|AV_EF_BITSTREAM|AV_EF_EXPLODE;
    CALL(avcodec_open2(p->decoder,codec,NULL));
    return 0;
}
static int begin_read(Input *p,const char *s,size_t n){
    NEED(n && !memchr(s,0,n),"A comparison path is missing or invalid.");
    p->path=strndup(s,n);
    NEED(p->path && !stat(p->path,&p->identity) && S_ISREG(p->identity.st_mode),"Choose a local movie file.");
    return open_track(p,0);
}
// The decoder emits pictures in presentation order. Never compare packet
// order, since codecs may use different decode delays and group lengths.
static int next_frame(Input *p){
    av_frame_unref(p->frame);
    while(!stopping){
        int r=avcodec_receive_frame(p->decoder,p->frame);
        if(r==0){
            NEED(!(p->frame->flags&AV_FRAME_FLAG_CORRUPT) && !p->frame->decode_error_flags,
                 "Corrupt decoded sample.");
            return 1;
        }
        if(r==AVERROR_EOF)return 0;
        if(r!=AVERROR(EAGAIN))CALL(r);
        NEED(!p->drained,"The decoder ended before providing the last samples.");
        do{
            av_packet_unref(p->packet);
            r=av_read_frame(p->format,p->packet);
        }while(!stopping && r>=0 && p->packet->stream_index!=p->track->index);
        NEED(!stopping,"Comparison stopped.");
        if(r==AVERROR_EOF){
            NEED(!p->format->pb || p->format->pb->error>=0,"Error reading the end of the file.");
            p->drained=1;
            CALL(avcodec_send_packet(p->decoder,NULL));
        }else{
            CALL(r);
            NEED(!(p->packet->flags&AV_PKT_FLAG_CORRUPT),"Damaged media packet.");
            CALL(avcodec_send_packet(p->decoder,p->packet));
            av_packet_unref(p->packet);
        }
    }
    NEED(0,"Comparison stopped.");
}

// Accumulate exact differences on native samples, without RGB conversion.
typedef struct {
    uint64_t changed,error;
    unsigned peak;
} Difference;
static Difference difference(const AVFrame *a,const AVFrame *b,int plane){
    Difference d={0};
    int w=a->width>>(plane!=0),h=a->height>>(plane!=0);
    for(int y=0;y<h;y++){
        const uint8_t *s=a->data[plane]+(ptrdiff_t)y*a->linesize[plane];
        const uint8_t *t=b->data[plane]+(ptrdiff_t)y*b->linesize[plane];
        if(!memcmp(s,t,(size_t)w))continue;
        int x=0;
        uint8x16_t hi=vdupq_n_u8(0);
        uint32x4_t sum=vdupq_n_u32(0);
        uint16x8_t count=vdupq_n_u16(0);
        for(;x+16<=w;x+=16){
            uint8x16_t delta=vabdq_u8(vld1q_u8(s+x),vld1q_u8(t+x));
            hi=vmaxq_u8(delta,hi);
            count=vpadalq_u8(count,vshrq_n_u8(vcgtq_u8(delta,vdupq_n_u8(0)),7));
            uint8x8_t q=vget_low_u8(delta);
            sum=vpadalq_u16(sum,vmull_u8(q,q));
            sum=vpadalq_u16(sum,vmull_high_u8(delta,delta));
        }
        d.changed+=vaddlvq_u16(count);
        d.error+=vaddlvq_u32(sum);
        d.peak=FFMAX(d.peak,vmaxvq_u8(hi));
        for(;x<w;x++){
            unsigned v=(unsigned)abs((int)s[x]-t[x]);
            d.changed+=v!=0;d.error+=v*v;d.peak=FFMAX(d.peak,v);
        }
    }
    return d;
}

typedef struct {
    AVFilterGraph *graph;
    AVFilterContext *src[2],*sink;
    AVFrame *result;
    int64_t total,seen,same,worst,most,peak_frame;
    int width,height,tags,trace;
    int colors[2][5];
    uint64_t accumulated;
    AVRational period;
    Difference sum[3];
    uint64_t max_error;
    double ssim_sum,ssim_low;
    int64_t first_change,last_change;
} Video;
static Video video;
static int build_graph(void){
    Video *v=&video;
    v->graph=avfilter_graph_alloc();
    v->result=av_frame_alloc();
    NEED(v->graph && v->result,"Cannot create the comparison graph.");
    v->graph->nb_threads=4;

    avfilter_graph_set_auto_convert(v->graph,AVFILTER_AUTO_CONVERT_NONE);
    AVFilterContext *ssim=NULL;
    const AVFilter *measure=avfilter_get_by_name("ssim");
    const AVFilter *input=avfilter_get_by_name("buffer"),*output=avfilter_get_by_name("buffersink");
    NEED(measure && input && output,"FFmpeg needs the SSIM filter for comparisons.");
    CALL(avfilter_graph_create_filter(&ssim,measure,"score","shortest=1:repeatlast=0",NULL,v->graph));
    for(int i=0;i<2;i++){
        char spec[180];
        snprintf(spec,sizeof spec,"video_size=%dx%d:pix_fmt=yuv420p:time_base=%d/%d:pixel_aspect=1/1",
                 v->width,v->height,v->period.num,v->period.den);
        CALL(avfilter_graph_create_filter(&v->src[i],input,i?"candidate":"reference",spec,NULL,v->graph));
        CALL(avfilter_link(v->src[i],0,ssim,i));
    }
    CALL(avfilter_graph_create_filter(&v->sink,output,"output",NULL,NULL,v->graph));
    CALL(avfilter_link(ssim,0,v->sink,0));
    CALL(avfilter_graph_config(v->graph,NULL));
    return 0;
}
static int similarity(double *score){
    Video *v=&video;
    if(!v->graph)CALL(build_graph());
    for(int i=0;i<2;i++){
        AVFrame *f=source[i].frame;
        // Only validated pairs reach this point. Express their common PTS
        // in frame units before passing them to the unscaled SSIM filter.
        f->pts=v->seen; f->duration=1; f->time_base=v->period;
        CALL(av_buffersrc_add_frame_flags(v->src[i],f,AV_BUFFERSRC_FLAG_KEEP_REF));
    }
    CALL(av_buffersink_get_frame(v->sink,v->result));
    const AVDictionaryEntry *e=av_dict_get(v->result->metadata,"lavfi.ssim.All",NULL,0);
    NEED(e && e->value,"Missing SSIM result.");
    char *end=NULL;
    *score=strtod(e->value,&end);
    NEED(end && !*end && isfinite(*score),"Invalid SSIM result.");
    av_frame_unref(v->result);
    return 0;
}
static int64_t display_count(AVStream *s){
    return s->nb_frames>0 && s->nb_frames<=100000000?s->nb_frames:-1;
}
static AVRational aspect(AVStream *s){
    AVRational a=s->sample_aspect_ratio.num?s->sample_aspect_ratio:s->codecpar->sample_aspect_ratio;
    return (a.num>0 && a.den>0)?a:(AVRational){1,1};
}
int32_t compare_start(const char *a,size_t an,const char *b,size_t bn){
    signal(SIGINT,cancel_read);signal(SIGTERM,cancel_read);
    av_log_set_level(AV_LOG_ERROR);
    CALL(begin_read(source,a,an));CALL(begin_read(source+1,b,bn));
    AVStream *x=source[0].track,*y=source[1].track;
    Video *v=&video;
    v->total=display_count(x);
    NEED(v->total>0 && display_count(y)==v->total,
         "The files need the same indexed frame count (%"PRId64" and %"PRId64").",
         x->nb_frames,y->nb_frames);
    v->width=x->codecpar->width;v->height=x->codecpar->height;
    NEED(v->width==y->codecpar->width && v->height==y->codecpar->height,
         "Frame dimensions differ (%dx%d and %dx%d).",v->width,v->height,y->codecpar->width,y->codecpar->height);
    NEED(!av_cmp_q(aspect(x),aspect(y)),"Pixel aspect ratios differ.");
    NEED(x->avg_frame_rate.num>0 && x->avg_frame_rate.den>0 && y->avg_frame_rate.num>0 && y->avg_frame_rate.den>0 &&
         !av_cmp_q(x->avg_frame_rate,y->avg_frame_rate),"Frame rates differ.");
    v->period=av_inv_q(x->avg_frame_rate);
    for(int i=0;i<2;i++){
        AVStream *s=source[i].track;
        AVCodecParameters *k=s->codecpar;
        NEED(s->start_time==0 && s->duration>0 &&
             !av_compare_ts(s->duration,s->time_base,v->total,v->period),
             "The video tracks must start at zero and cover complete display frames.");
        int *c=v->colors[i];
        c[0]=k->color_range;c[1]=k->color_space;c[2]=k->color_primaries;c[3]=k->color_trc;c[4]=k->chroma_location;
    }
    v->tags=!memcmp(v->colors[0],v->colors[1],sizeof v->colors[0]);
    v->first_change=v->last_change=v->worst=v->most=v->peak_frame=-1;
    v->ssim_low=1.;
    return 0;
}
void compare_trace(void){video.trace=1;}
int32_t compare_picture(void){
    Video *v=&video;
    int a=next_frame(source),b=next_frame(source+1);
    if(a<0 || b<0)return -1;
    NEED(a==b && ((a && v->seen<v->total) || (!a && v->seen==v->total)),
         "Decoded lengths differ or a frame is missing at frame %"PRId64".",v->seen);
    if(!a)return 0;
    for(int i=0;i<2;i++){
        AVFrame *f=source[i].frame;
        AVStream *s=source[i].track;
        NEED(f->format==AV_PIX_FMT_YUV420P && f->width==v->width && f->height==v->height &&
             !(f->flags&AV_FRAME_FLAG_INTERLACED),
             "Input %d changed picture format at frame %"PRId64".",i+1,v->seen);
        NEED(f->pts!=AV_NOPTS_VALUE && !av_compare_ts(f->pts,s->time_base,v->seen,v->period) &&
             (f->duration==0 || !av_compare_ts(f->duration,s->time_base,1,v->period)),
             "Input %d left the expected timeline at frame %"PRId64".",i+1,v->seen);
        NEED((int)f->color_range==v->colors[i][0] && (int)f->colorspace==v->colors[i][1] &&
             (int)f->color_primaries==v->colors[i][2] && (int)f->color_trc==v->colors[i][3] &&
             (int)f->chroma_location==v->colors[i][4],
             "Input %d changed color interpretation at frame %"PRId64".",i+1,v->seen);
    }
    uint64_t sse=0;
    double score=1.;
    unsigned prior=FFMAX(v->sum[0].peak,FFMAX(v->sum[1].peak,v->sum[2].peak));
    for(int i=0;i<3;i++){
        Difference r=difference(source[0].frame,source[1].frame,i);
        sse+=r.error;
        v->sum[i].changed+=r.changed;
        v->sum[i].error+=r.error;
        v->sum[i].peak=FFMAX(r.peak,v->sum[i].peak);
        if(r.peak>prior)v->peak_frame=v->seen;
    }
    NEED(UINT64_MAX-v->accumulated>=sse,"Squared video error exceeds the counter range.");
    v->accumulated+=sse;
    // Optional stream for matching the error at the same frame across
    // three independent passes. No frame arrays are retained by Blood.
    if(v->trace)NEED(fprintf(stderr,"sample-error %"PRId64" %"PRIu64"\n",v->seen,sse)>0,
                     "Cannot report per-frame errors.");
    if(sse){
        if(v->first_change<0)v->first_change=v->seen;
        v->last_change=v->seen;
        if(sse>v->max_error){v->max_error=sse;v->most=v->seen;}
        CALL(similarity(&score));
        if(v->worst<0 || score<v->ssim_low){
            v->ssim_low=score;v->worst=v->seen;
        }
    }else v->same++;
    v->ssim_sum+=score;
    v->seen++;
    if(v->seen==1 || !(v->seen%120) || v->seen==v->total)
        fprintf(stderr,"frames %"PRId64" %"PRId64"\n",v->seen,v->total);
    return 1;
}

#include "sound.inc"
static void print_video(void){
    Video *v=&video;
    uint64_t total=(uint64_t)v->width*v->height*v->seen*3/2;
    uint64_t errors=v->accumulated;
    printf("\"video\":{\"width\":%d,\"height\":%d,\"fpsNumerator\":%d,\"fpsDenominator\":%d,"
           "\"frames\":%"PRId64",\"exactFrames\":%"PRId64",\"samples\":%"PRIu64","
           "\"firstChange\":%"PRId64",\"lastChange\":%"PRId64",\"worstSSIMFrame\":%"PRId64","
           "\"largestErrorFrame\":%"PRId64",\"peakFrame\":%"PRId64","
           "\"meanSSIM\":%.12f,\"minimumSSIM\":%.9f,\"matchingTags\":%s,\"colorTags\":[",
           v->width,v->height,v->period.den,v->period.num,v->seen,v->same,total,v->first_change,v->last_change,
           v->worst,v->most,v->peak_frame,v->ssim_sum/v->seen,v->ssim_low,yes(v->tags));
    for(int i=0;i<2;i++){
        int *q=v->colors[i];
        printf("%s[%d,%d,%d,%d,%d]",i?",":"",q[0],q[1],q[2],q[3],q[4]);
    }
    printf("],\"psnrDB\":");
    if(errors)printf("%.8f",10*log10(65025.*total/errors));else printf("null");
    printf(",\"worstFrameSquaredError\":%"PRIu64",\"squaredError\":%"PRIu64,v->max_error,errors);
    printf(",\"planes\":[");
    for(int i=0;i<3;i++){
        Difference r=v->sum[i];
        printf("%s{\"name\":\"%s\",\"changed\":%"PRIu64",\"maxDifference\":%u,\"squaredError\":%"PRIu64"}",
               i?",":"",i==0?"Y":i==1?"Cb":"Cr",r.changed,r.peak,r.error);
    }
    printf("]}");
}
int32_t compare_finish(void){
    NEED(video.total>0 && video.seen==video.total,"Incomplete comparison.");
    fprintf(stderr,"audio\n");
    for(int i=0;i<2;i++)end_track(source+i);
    CALL(check_audio());
    NEED(!stopping && unchanged(source) && unchanged(source+1),"Comparison cancelled or input changed.");
    int same=video.same==video.total && video.tags && sound.exact;
    printf("{\"schema\":1,\"exact\":%s,",yes(same));
    print_video();putchar(',');print_audio();puts("}");
    NEED(!fflush(stdout) && !ferror(stdout),"Could not write the comparison.");
    return same;
}
void compare_close(void){
    for(int i=0;i<2;i++){
        end_track(source+i);
        free(source[i].path);source[i].path=NULL;
    }
    avfilter_graph_free(&video.graph);
    av_frame_free(&video.result);
}
