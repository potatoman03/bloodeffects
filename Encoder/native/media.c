// FFmpeg 8 / Apple Silicon ABI. One media context per worker process.
// Timeline policy, timing, packet selection and draining are driven by Blood.
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
#include <libavutil/display.h>
#include <CoreVideo/CoreVideo.h>
#include <Accelerate/Accelerate.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int64_t frames, fps_num, fps_den, sample_rate, width, height, delay, pcm;
} Info;

typedef struct {
    int64_t pts, dts, duration;
    int32_t stream, sync;
} Sample;

static AVFormatContext *in, *out;
static AVStream *video, *audio, *vout, *aout;
static AVCodecContext *decoder, *encoder;
static AVPacket *input, *output;
static AVFrame *picture;
static AVRational period, audio_unit;
static CVPixelBufferPoolRef pool;
static int64_t frames_written, planned;
static int progress;
static char *target, *scratch;
static struct stat opened_stat;
static volatile sig_atomic_t interrupted;
static void stop_work(int signo) { (void)signo; interrupted = 1; }
static int problem(const char *where, int rc) {
    char msg[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(rc, msg, sizeof(msg));
    fprintf(stderr, "%s: %s\n",where,msg);
    return -1;
}
#define CHECK(call) do { int status_ = (call); if(status_==-1) return -1; if(status_<0) return problem(#call,status_); } while(0)
#define REQUIRE(test,why) do { if(!(test)) { fprintf(stderr,"%s\n",why);return -1; } } while(0)

#include <stddef.h>
// A writer may group an entire second of AAC before its first video
// packet. A shorter scan can leave both the pixel format and reorder depth
// unknown. Limit compressed read-ahead independently of elapsed media time.
static int inspect_tracks(void){
    in->max_analyze_duration=5*AV_TIME_BASE;
    in->probesize=2*1024*1024;
    return avformat_find_stream_info(in,NULL);
}
#include "fresh_io.inc"
#include "reuse.inc"
#include "audio.inc"
#include "decode.inc"
#include "render.inc"
#include "cpu.inc"
#include "splice.inc"
static int smart, patch_mbps, first_patch_packet;
static int64_t compressed_frames;
static int64_t next_presentation;
static uint64_t outstanding_pts;
static SpliceConfig config;
#include "bridge.inc"
#include "fresh.inc"
#include "host.inc"

int32_t be_version(void){ return avformat_version() >> 16; }
void be_close(void) {
    fresh_close();
    host_close();
    close_audio();
    av_packet_free(&input);
    av_packet_free(&output);
    av_frame_free(&picture);
    avcodec_free_context(&encoder);
    avcodec_free_context(&decoder);
    fast_close();
    if(converter){VTPixelTransferSessionInvalidate(converter);CFRelease(converter);}
    if (pool) CVPixelBufferPoolRelease(pool);
    if (pool_ceiling) CFRelease(pool_ceiling);
    if (out && out->pb) avio_closep(&out->pb);
    avformat_free_context(out);
    close_source(&in);
    if (scratch) unlink(scratch);
    free(asset_file); free(reference_file);
    free(target);
    free(scratch);
}

int32_t be_open(const char *path, size_t n, Info *info) {
    signal(SIGINT,stop_work);
    signal(SIGTERM,stop_work);
    av_log_set_level(AV_LOG_ERROR);
    REQUIRE(n && !memchr(path,0,n),"Invalid media path.");
    char *file = strndup(path,n);
    struct stat st;
    int exists = file && stat(file,&st)==0 && S_ISREG(st.st_mode);
    if (!exists) { free(file); return problem("Expected a local regular file", AVERROR(ENOENT)); }
    opened_stat=st;
    AVDictionary *opts=NULL;
    av_dict_set(&opts,"protocol_whitelist","file",0);
    const AVInputFormat *mov=av_find_input_format("mov");
    int result=open_source(file,mov,&opts);
    av_dict_free(&opts);
    free(file);
    CHECK(result);
    // MOV's sample tables contain dimensions, extradata and packet durations.
    // Avoid probing via a software decoder, which allocates an extra picture pool.
    for (unsigned j=0;j<in->nb_streams;j++){
        AVStream *s=in->streams[j];
        AVCodecParameters *p=s->codecpar;
        if (p->codec_type==AVMEDIA_TYPE_VIDEO && !(s->disposition&AV_DISPOSITION_ATTACHED_PIC)){
            REQUIRE(!video,"Multiple video tracks are unsupported.");
            video=s;
        } else if (p->codec_type==AVMEDIA_TYPE_AUDIO){
            REQUIRE(!audio,"Multiple audio tracks are unsupported.");
            audio=s;
        } else if (p->codec_type==AVMEDIA_TYPE_SUBTITLE) {
            REQUIRE(0,"Subtitle tracks require a different exporter.");
        }
    }
    REQUIRE(video && video->nb_frames>0 && video->duration>0,"Expected an indexed MOV/MP4 video.");
    AVCodecParameters *p=video->codecpar;
    REQUIRE(p->codec_id==AV_CODEC_ID_H264 || p->codec_id==AV_CODEC_ID_HEVC ||
            p->codec_id==AV_CODEC_ID_PRORES, "Expected H.264, HEVC or a ProRes 422 movie.");
    REQUIRE(p->width>0 && p->height>0 && p->width<=8192 && p->height<=8192 &&
        !(p->width%2 || p->height%2), "Unsupported dimensions.");
    REQUIRE(video->nb_frames<=100000000,"Too many samples.");
    AVRational rate=video->avg_frame_rate;
    if (!rate.num || !rate.den) {
        av_reduce(&rate.num,&rate.den,video->nb_frames*video->time_base.den,
                  video->duration*video->time_base.num,1000000);
    }
    REQUIRE(rate.num>0 && rate.den>0 && av_q2d(rate)>=1 && av_q2d(rate)<=240,
            "Unsupported frame rate.");
    // The parallel queues use one immutable sequence clock. A source
    // change can inspect the next stream without writing that shared value.
    AVRational next_period=av_inv_q(rate);
    if(fresh.ready){
        REQUIRE(!av_cmp_q(period,next_period),"Sources have different frame rates.");
    }else period=next_period;
    REQUIRE(!audio || ((audio->codecpar->codec_id==AV_CODEC_ID_AAC || pcm_codec(audio->codecpar->codec_id)) &&
        audio->codecpar->sample_rate>=8000 && audio->codecpar->sample_rate<=192000),
        "Expected AAC, supported linear PCM or no audio.");
    audio_unit=(AVRational){1,audio?audio->codecpar->sample_rate:1};
    *info=(Info){video->nb_frames,rate.num,rate.den,audio?audio_unit.den:0,p->width,p->height,p->video_delay, audio && pcm_codec(audio->codecpar->codec_id)};
    if(!input)input=av_packet_alloc();
    if(!output)output=av_packet_alloc();
    if(!picture)picture=av_frame_alloc();
    REQUIRE(input && output && picture,"Failed to allocate media buffers.");
    return 0;
}
// One probe process can inspect many independent, approved assets. Unlike
// assembly, a probe list imposes no shared track or decoder configuration.
int32_t be_inspect(const char *path,size_t n,Info *info) {
    if(interrupted)return problem("Cancelled",AVERROR_EXIT);
    REQUIRE(!in && !out,"An inspection requires an idle reader.");
    int rc=be_open(path,n,info);
    video=audio=NULL;
    close_source(&in);
    return rc;
}
#include "chain.inc"
static enum AVPixelFormat hardware(AVCodecContext *ctx,const enum AVPixelFormat *fmts){
    (void) ctx;
    for(;*fmts!=AV_PIX_FMT_NONE;fmts++)
        if(*fmts==AV_PIX_FMT_VIDEOTOOLBOX) return *fmts;
    return AV_PIX_FMT_NONE;
}
static int prepare_codecs(int mode,int mbps,int quality){
    cpu_output=quality==5||quality==6;
    match_preset=quality==9?MATCH_AE:quality==10?MATCH_PR:0;
    REQUIRE(!match_preset || (mode==1 && !smart && bridge_active!=1),
            "A matched output requires a fresh H.264 export.");
    int main_profile=quality==3||quality==4||cpu_output||match_preset;
    REQUIRE(!cpu_output || mode==1,"CPU exports require H.264.");
    int cbr=quality==2||(main_profile && !match_preset);
    quality=quality==1;
    if(!smart){
    // Read the bitstream timing and color tags before configuring VideoToolbox.
    // Keep the compressed copy path entirely decoder-free.
    CHECK(inspect_tracks());
    }
    const AVCodecParameters *p=video->codecpar;
    if(match_preset){
        REQUIRE((p->codec_id==AV_CODEC_ID_H264 || p->codec_id==AV_CODEC_ID_HEVC) &&
            p->format==AV_PIX_FMT_YUV420P && p->color_range!=AVCOL_RANGE_JPEG &&
            p->color_space==AVCOL_SPC_BT709 &&
            (p->field_order==AV_FIELD_PROGRESSIVE || p->field_order==AV_FIELD_UNKNOWN) &&
            (p->sample_aspect_ratio.num==0 || p->sample_aspect_ratio.num==p->sample_aspect_ratio.den),
            "Match needs square-pixel, progressive 8-bit Rec.709 4:2:0 H.264 or HEVC. Use a standard profile or the host for other inputs.");
        fprintf(stderr,"Matching %s on progressive Rec.709 input. VBR with picture reordering.\n",
                match_preset==MATCH_AE?"After Effects (8 bpc)":"Premiere (SDR)");
    }
    const AVCodec *d=avcodec_find_decoder(p->codec_id);
    const AVCodec *e=avcodec_find_encoder_by_name(cpu_output?"libx264":mode==2?"hevc_videotoolbox":"h264_videotoolbox");
    REQUIRE(d && e,cpu_output?"This FFmpeg installation has no libx264 encoder.":"VideoToolbox codec unavailable.");
    int use_fast=!quality && fast_open(p);
    if(!use_fast) decoder=avcodec_alloc_context3(d);
    encoder=avcodec_alloc_context3(e);
    REQUIRE((use_fast || decoder) && encoder,"Couldn't create codec contexts.");
    if(!use_fast) {
    CHECK(avcodec_parameters_to_context(decoder,p));
    decoder->thread_count=1;
    decoder->get_format=hardware;
    decoder->pkt_timebase=video->time_base;
    CHECK(av_hwdevice_ctx_create(&decoder->hw_device_ctx,AV_HWDEVICE_TYPE_VIDEOTOOLBOX,NULL,NULL,0));
    CHECK(avcodec_open2(decoder,d,NULL));
    }
    fprintf(stderr,"VideoToolbox %s decoder / %s encoder.\n",use_fast?"pipelined":"ordered",cpu_output?"CPU H.264":mode==2?"HEVC":"H.264");
    if(p->codec_id==AV_CODEC_ID_PRORES){
        REQUIRE(p->format==AV_PIX_FMT_YUV422P10LE && p->color_range==AVCOL_RANGE_MPEG &&
            p->color_space==AVCOL_SPC_BT709 && p->color_trc==AVCOL_TRC_BT709 &&
            p->color_primaries==AVCOL_PRI_BT709 &&
            (p->field_order==AV_FIELD_PROGRESSIVE || p->field_order==AV_FIELD_UNKNOWN),
            "ProRes input must be progressive, limited-range 422 with Rec.709 tags.");
    } else {
        REQUIRE(p->color_trc!=AVCOL_TRC_SMPTE2084 && p->color_trc!=AVCOL_TRC_ARIB_STD_B67 &&
            p->bits_per_raw_sample<=8, "Encode mode requires 8-bit SDR.");
    }
    encoder->width=p->width;
    encoder->height=p->height;
    encoder->time_base=period;
    encoder->framerate=av_inv_q(period);
    encoder->pix_fmt=AV_PIX_FMT_VIDEOTOOLBOX;
    encoder->bit_rate=(int64_t)mbps*1000000;
    encoder->gop_size=av_rescale_q(2,(AVRational){1,1},period);
    // The match profiles use reordered, variable-rate Main output.
    encoder->max_b_frames=match_preset?2:0;
    encoder->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
    encoder->color_range=p->color_range;
    encoder->colorspace=p->color_space;
    encoder->color_trc=p->color_trc;
    encoder->color_primaries=p->color_primaries;
    encoder->sample_aspect_ratio=p->sample_aspect_ratio;
    if (main_profile) {
        REQUIRE(p->color_space==AVCOL_SPC_BT709 &&
                p->color_range!=AVCOL_RANGE_JPEG &&
                (p->color_trc==AVCOL_TRC_BT709 || p->color_trc==AVCOL_TRC_UNSPECIFIED) &&
                (p->color_primaries==AVCOL_PRI_BT709 || p->color_primaries==AVCOL_PRI_UNSPECIFIED),
                "The Main presets assume limited-range BT.709 footage. Check color tags.");
        // These explicit presets interpret missing primaries and TRC as 709.
        encoder->color_range=AVCOL_RANGE_MPEG;
        encoder->color_primaries=AVCOL_PRI_BT709;
        encoder->color_trc=AVCOL_TRC_BT709;
    }
    // A 709 matrix without declared primaries/transfer is common in camera
    // output. Keep unspecified values instead of synthesizing a new grade.
    encoder->sw_pix_fmt=AV_PIX_FMT_NV12;
    if(cpu_output){
        CHECK(cpu_configure(encoder,mbps,0));
    }else{
        CHECK(av_opt_set(encoder->priv_data,"profile",mode==2||main_profile||(smart&&p->profile==AV_PROFILE_H264_MAIN)?"main":"high",0));
        CHECK(av_opt_set_int(encoder->priv_data,"allow_sw",0,0));
        CHECK(av_opt_set_int(encoder->priv_data,"realtime",(quality||match_preset)?0:1,0));
        if(!quality && !match_preset) CHECK(av_opt_set_int(encoder->priv_data,"prio_speed",1,0));
        if(cbr) CHECK(av_opt_set_int(encoder->priv_data,"constant_bit_rate",1,0));
    }
    CHECK(avcodec_open2(encoder,e,NULL));
    if(smart){
        REQUIRE(splice_compatible(p,encoder,&config) && encoder->extradata[0]==0,
            "Cannot mix these H.264 parameter sets. Choose H.264 for a full encode.");
        first_patch_packet=1;
        return 0;
    }
    CHECK(avcodec_parameters_from_context(vout->codecpar,encoder));
    vout->codecpar->codec_tag = mode==2 ? MKTAG('h','v','c','1') : 0;
    return 0;
}

int32_t be_bridge(int32_t mbps,int64_t frames,int32_t profile){
    struct stat sink;
    REQUIRE(frames>0 && frames<=100000000 && mbps>=1 && mbps<=500 && !out &&
            !fstat(STDOUT_FILENO,&sink) && S_ISFIFO(sink.st_mode),
            "The native video transport requires a Premiere pipe.");
    REQUIRE(!av_packet_side_data_get(video->codecpar->coded_side_data,video->codecpar->nb_coded_side_data,
            AV_PKT_DATA_DISPLAYMATRIX),"Rotation needs the Premiere renderer.");
    signal(SIGPIPE,SIG_IGN);
    planned=frames;
    audio=NULL;
    CHECK(avformat_alloc_output_context2(&out,NULL,"mp4",NULL));
    vout=avformat_new_stream(out,NULL);
    REQUIRE(vout,"Cannot allocate a video description.");
    vout->time_base=video->time_base;
    REQUIRE(profile==7 || profile==10,"Unknown native video profile.");
    bridge_active=profile==7?1:2;
    if(profile==7)return fresh_open(mbps);
    CHECK(prepare_codecs(1,mbps,profile));
    return bridge_match_header(vout->codecpar);

}
int32_t be_start(const char *file,size_t n,int32_t mode,int32_t mbps,int32_t quality,int32_t recode, int64_t expected) {
    REQUIRE(video->codecpar->codec_id!=AV_CODEC_ID_PRORES || mode==1 || mode==2,
            "Select H.264 or HEVC to encode a ProRes master.");
    REQUIRE(!audio || !pcm_codec(audio->codecpar->codec_id) || recode,"PCM in MP4 needs an AAC pass.");
    prepared_sound=(quality==11 || quality==12);
    if(prepared_sound){
        struct stat sidecar;
        REQUIRE(mode==1 && audio && recode && !fstat(STDIN_FILENO,&sidecar) &&
                S_ISREG(sidecar.st_mode) && sidecar.st_size>=8,
                "Expected a private AAC track from blood-sound.");
        quality-=2;
    }
    planned=expected;
    progress=getenv("BLOOD_PROGRESS")!=NULL;
    REQUIRE(n && !memchr(file,0,n),"Invalid output path.");
    target=strndup(file,n);
    struct stat st;
    REQUIRE(target && lstat(target,&st)<0 && errno==ENOENT,"Destination already exists or is inaccessible.");
    char *tmp=NULL;
    REQUIRE(asprintf(&tmp,"%s.partial.XXXXXX",target)>0,"Cannot create temporary path.");
    int fd=mkstemp(tmp);
    if(fd<0){free(tmp);return problem("Create temporary output",AVERROR(errno));}
    close(fd);
    scratch=tmp;
    CHECK(avformat_alloc_output_context2(&out,NULL,"mp4",scratch));
    vout=avformat_new_stream(out,NULL);
    REQUIRE(vout,"Cannot allocate output.");
    vout->time_base=video->time_base;
    vout->avg_frame_rate=av_inv_q(period);
    vout->sample_aspect_ratio=video->sample_aspect_ratio;
    if (mode) {
        REQUIRE(!av_packet_side_data_get(video->codecpar->coded_side_data,video->codecpar->nb_coded_side_data,
            AV_PKT_DATA_DISPLAYMATRIX),"Rotated video requires orientation-aware rendering.");
        if(quality==7 || quality==8){
            CHECK(fresh_open(mbps));
        }else if(mode==3){
            smart=1;
            patch_mbps=mbps;
            CHECK(inspect_tracks());
            const AVCodecParameters *p=video->codecpar;
            REQUIRE(p->codec_id==AV_CODEC_ID_H264 && !p->video_delay &&
                    p->codec_tag==MKTAG('a','v','c','1') &&
                    p->color_range!=AVCOL_RANGE_JPEG && p->format==AV_PIX_FMT_YUV420P &&
                    (p->field_order==AV_FIELD_PROGRESSIVE || p->field_order==AV_FIELD_UNKNOWN) &&
                    p->color_trc!=AVCOL_TRC_SMPTE2084 && p->color_trc!=AVCOL_TRC_ARIB_STD_B67 &&
                    p->extradata_size>0 && !splice_parse_avcc(p->extradata,p->extradata_size,&config),
                    "Smart cuts require compatible H.264 without B-frames. Choose a full encode.");
            CHECK(avcodec_parameters_copy(vout->codecpar,p));
        }else CHECK(prepare_codecs(mode,mbps,quality));
    } else {
        CHECK(avcodec_parameters_copy(vout->codecpar,video->codecpar));
    }
    if(audio) {
        aout=avformat_new_stream(out,NULL);
        REQUIRE(aout,"Cannot allocate audio stream.");
        CHECK(avcodec_parameters_copy(aout->codecpar,audio->codecpar));
        aout->codecpar->codec_tag=0;
        aout->time_base=audio_unit;
        if(recode) CHECK(audio_prepare(recode));
    }
    // A millisecond movie clock rounds 3 frames at 30000/1001 to
    // 100 ms and can truncate the tail of an edit list. Represent both
    // presentation clocks exactly whenever the muxer permits it.
    int64_t scale=period.den;
    if(audio){
        int64_t merged=scale / av_gcd(scale,audio_unit.den) * audio_unit.den;
        if(merged<=INT_MAX)scale=merged;
    }
    if(prepared_sound){
        CHECK(av_opt_set_int(out->priv_data,"use_editlist",1,0));
        if(90000%period.den==0)scale=90000;
    }
    CHECK(av_opt_set_int(out->priv_data,"movie_timescale",scale,0));
    out->max_interleave_delta=fresh.ready?20000000:500000;
    CHECK(avio_open(&out->pb,scratch,AVIO_FLAG_WRITE));
    if(!fresh.ready)CHECK(avformat_write_header(out,NULL));
    return 0;
}
int32_t be_seek(int64_t frame){
    // Land before the cut so interleaved audio packets can be found as well.
    int64_t lead=adec?av_rescale_q_rnd(2048,audio_unit,period,AV_ROUND_UP):1;
    if(fresh.ready)lead+=fresh.delay;
    int64_t pos=av_rescale_q(frame>lead?frame-lead:0,period,video->time_base);
    // Seeking to the first video picture can omit AAC encoder delay packets.
    // Anchor an initial audio decode on the earliest pre-roll unit so AAC
    // overlap is primed before the waveform begins, including a return to 0.
    int anchored=0;
    if(adec && !pos) {
        const AVIndexEntry *first=avformat_index_get_entry(audio,0);
        if(first && first->timestamp<0)
            anchored=av_seek_frame(in,audio->index,first->timestamp,AVSEEK_FLAG_BACKWARD)>=0;
    }
    if(!anchored) CHECK(av_seek_frame(in,video->index,pos,AVSEEK_FLAG_BACKWARD));
    if(decoder) avcodec_flush_buffers(decoder);
    if(adec) avcodec_flush_buffers(adec);
    return 0;
}
static int is_idr(const AVPacket *pkt){
    if(!(pkt->flags&AV_PKT_FLAG_KEY))return 0;
    AVCodecParameters *p=video->codecpar;
    if(p->codec_id==AV_CODEC_ID_PRORES)return 1;
    int hevc=p->codec_id==AV_CODEC_ID_HEVC;
    int offset=hevc?21:4;
    if(p->extradata_size<=offset || p->extradata[0]!=1)return 0;
    int len=(p->extradata[offset]&3)+1;
    const uint8_t *data=pkt->data;
    size_t left=pkt->size;
    while(left>=(size_t)len){
        uint32_t size=0;
        for(int j=0;j<len;j++)size=(size<<8)|*data++;
        left-=len;
        if(size==0 || size>left)return 0;
        int type=hevc?(data[0]>>1)&63:data[0]&31;
        if(hevc?(type==19||type==20):type==5)return 1;
        data+=size; left-=size;
    }
    return 0;
}
int32_t be_next(Sample *s){
    for(;;) {
        if(interrupted)return problem("Cancelled",AVERROR_EXIT);
        av_packet_unref(input);
        int status=av_read_frame(in,input);
        if(status==AVERROR_EOF)return 0;
        CHECK(status);
        int vid=input->stream_index==video->index;
        if(!vid && (!audio || input->stream_index!=audio->index)) continue;
        REQUIRE(input->pts!=AV_NOPTS_VALUE && input->dts!=AV_NOPTS_VALUE &&
                !(input->flags&AV_PKT_FLAG_CORRUPT),"Missing timing or corrupt packet.");
        AVRational base=vid?video->time_base:audio->time_base;
        AVRational unit=vid?period:audio_unit;
        *s=(Sample){av_rescale_q(input->pts,base,unit),av_rescale_q(input->dts,base,unit),
                    av_rescale_q(input->duration,base,unit),vid?1:2,vid?is_idr(input):0};
        if(vid) {
            REQUIRE(s->duration==1 && llabs(input->pts-av_rescale_q(s->pts,unit,base))<=1,
                "Expected a constant frame rate and a regular presentation timeline.");
        }
        return 1;
    }
}
static int mux(AVPacket *pkt,AVStream *str,AVRational base) {
    if(fresh.ready && !fresh.started){
        REQUIRE(str==aout && !av_cmp_q(base,audio_unit),"Unexpected packet before first video sample.");
        return fresh_audio(pkt);
    }
    if(bridge_active){
        REQUIRE(str==vout,"Premiere owns the final audio mix.");
        if(bridge_active==2){
            REQUIRE(pkt->dts==frames_written-FFMIN(2,planned-1),"Invalid native decode timestamp.");
            CHECK(pack_picture(pkt,&bridge_config,frames_written==0,1));
        }else{
            REQUIRE(pkt->pts==frames_written && pkt->dts==pkt->pts,"Unexpected native video time.");
        }
        CHECK(bridge_packet(pkt,pkt->pts));
        frames_written++;
        av_packet_unref(pkt);
        return 0;
    }
    pkt->stream_index=str->index;
    pkt->pos=-1;
    av_packet_rescale_ts(pkt,base,str->time_base);
    CHECK(av_interleaved_write_frame(out,pkt));
    if(str==vout){
        frames_written++;
        if(progress && (frames_written==1 || frames_written%64==0 || frames_written==planned))
            fprintf(stderr,"render %"PRId64" %"PRId64"\n",frames_written,planned);
    }
    return 0;
}
int32_t be_copy(int64_t shift){
    int vid=input->stream_index==video->index;
    AVRational unit=vid?period:audio_unit;
    av_packet_rescale_ts(input,vid?video->time_base:audio->time_base,unit);
    if(vid && smart) {
        REQUIRE(input->dts==input->pts && input->pts+shift==frames_written,
                "Source packet is reordered or off the output frame grid.");
    }
    input->pts+=shift;
    input->dts+=shift;
    return mux(input,vid?vout:aout,unit);
}
int32_t be_send(int32_t flush){
    if(fast.session) return fast_send(flush);
    CHECK(avcodec_send_packet(decoder,flush?NULL:input));
    return 0;
}
int32_t be_picture(int64_t *pts,size_t len){
    REQUIRE(len,"Missing timing pointer.");
    av_frame_unref(picture);
    if(fast.session) {
        int ok=fast_receive();
        if(ok<=0)return ok;
    }else{
    int result=avcodec_receive_frame(decoder,picture);
    if(result==AVERROR(EAGAIN) || result==AVERROR_EOF)return 0;
    CHECK(result);
    }
    REQUIRE(picture->format==AV_PIX_FMT_VIDEOTOOLBOX && picture->data[3],"No hardware picture.");
    CVPixelBufferRef buf=(CVPixelBufferRef)picture->data[3];
    OSType pix=CVPixelBufferGetPixelFormatType(buf);
    REQUIRE(video->codecpar->codec_id==AV_CODEC_ID_PRORES || pix==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
            pix==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,"Only NV12 SDR hardware frames supported.");
    REQUIRE(picture->width==encoder->width && picture->height==encoder->height &&
            picture->pts!=AV_NOPTS_VALUE,"Resolution change or missing timestamp.");
    pts[0]=av_rescale_q(picture->pts,video->time_base,period);
    return 1;
}
static int drain_encoder(void){
    for(;;){
        int result=avcodec_receive_packet(encoder,output);
        if(result==AVERROR(EAGAIN)||result==AVERROR_EOF)return 0;
        CHECK(result);
        if(smart){
            REQUIRE(output->pts==frames_written && output->dts==frames_written,
                    "New pictures do not match the edit timeline.");
            CHECK(splice_pack(output,&config,first_patch_packet));
            first_patch_packet=0;
        }
        if(match_preset){
            // VideoToolbox can return depth-two reordering while FFmpeg
            // reports only one frame of decode lead. Give the muxer a
            // regular decode clock. Preserve each original presentation
            // stamp, including the final incomplete group.
            output->dts=compressed_frames-FFMIN(2,planned-1);
            REQUIRE(output->pts>=next_presentation && output->pts<planned &&
                    output->pts>=output->dts && output->pts-next_presentation<64,
                    "A matched picture arrived outside the presentation window.");
            uint64_t bit=UINT64_C(1)<<(output->pts-next_presentation);
            REQUIRE(!(outstanding_pts&bit),"Duplicate presentation timestamp.");
            outstanding_pts|=bit;
            while(outstanding_pts&1){outstanding_pts>>=1;next_presentation++;}
        }
        compressed_frames++;
        output->duration=1;
        CHECK(mux(output,vout,period));
    }
}
int32_t be_encode(int64_t frame,int32_t effect){
    if(video->codecpar->codec_id==AV_CODEC_ID_PRORES) CHECK(render_frame(-1));
    if(match_preset){
        CVPixelBufferRef buf=(CVPixelBufferRef)picture->data[3];
        REQUIRE(buf && CVPixelBufferGetPixelFormatType(buf)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
                CVPixelBufferGetPlaneCount(buf)==2 && CVPixelBufferGetWidthOfPlane(buf,0)>=picture->width &&
                CVPixelBufferGetHeightOfPlane(buf,0)>=picture->height &&
                CVPixelBufferGetWidthOfPlane(buf,1)>=picture->width/2 &&
                CVPixelBufferGetHeightOfPlane(buf,1)>=picture->height/2,
                "Match expected a limited-range NV12 render surface.");
        CHECK(render_frame(MATCH_SURFACE));
    }
    if(effect)CHECK(render_frame(effect));
    picture->time_base=period;
    picture->pts=frame;
    picture->duration=1;
    picture->pict_type=AV_PICTURE_TYPE_NONE;
    picture->flags &= ~AV_FRAME_FLAG_KEY;
    CHECK(cpu_output?cpu_submit(encoder,picture):avcodec_send_frame(encoder,picture));
    av_frame_unref(picture);
    return drain_encoder();
}
int64_t be_sync(int64_t first,int64_t end) {
    return splice_next_sync(video,period,first,end);
}

// A run starts with an encoder IDR. Output from this encoder is drained
// before resuming passthrough, which must also begin on a verified IDR.
int32_t be_segment(int32_t render) {
    REQUIRE(smart,"Unexpected selective transfer.");
    if(encoder && !render){
        CHECK(avcodec_send_frame(encoder,NULL));
        CHECK(drain_encoder());
        av_frame_unref(picture);
        avcodec_free_context(&encoder);
        avcodec_free_context(&decoder);
        fast_close();
    }
    if(render && !encoder) CHECK(prepare_codecs(1,patch_mbps,0));
    return 0;
}
int32_t be_finish(int64_t expected){
    if(fresh.ready){
        CHECK(fresh_finish());
        REQUIRE(in && in->url && path_still_matches(in->url,&opened_stat),
                "Source changed while rendering.");
    }
    if(aenc)CHECK(audio_end(av_rescale_q(expected,period,audio_unit)));
    if(encoder){
        CHECK(avcodec_send_frame(encoder,NULL));
        CHECK(drain_encoder());
    }
    REQUIRE(!match_preset || (next_presentation==expected && !outstanding_pts),
            "Matched output has missing pictures.");
    REQUIRE(!interrupted && frames_written==expected,"Output frame count mismatch.");
    if(bridge_active)return bridge_packet(NULL,frames_written);
    CHECK(av_write_trailer(out));
    avio_flush(out->pb);
    CHECK(out->pb->error);
    CHECK(avio_closep(&out->pb));
    CHECK(map_commit());
    REQUIRE(!interrupted,"Cancelled before commit.");
    if(renamex_np(scratch,target,RENAME_EXCL)<0)return problem("Cannot publish output",AVERROR(errno));
    if(progress)fprintf(stderr,"frames %"PRId64" %"PRId64" 0 mp4\n",
                        frames_written-compressed_frames,compressed_frames);
    if(smart)fprintf(stderr,"Copied %"PRId64" video frames, encoded %"PRId64".\n",
                      frames_written-compressed_frames,compressed_frames);
    free(scratch); scratch=NULL;
    return 0;
}

#include "local.inc"
