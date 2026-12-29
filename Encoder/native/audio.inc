// AAC-LC cuts that fall between access units. Decode into a one-frame FIFO
// and encode a single continuous AAC track with only one priming interval.
#include <libavutil/audio_fifo.h>
#include <libswresample/swresample.h>
static SwrContext *to_float;
static AVFrame *planar;
static int pcm_codec(enum AVCodecID codec){
    switch(codec) {
        case AV_CODEC_ID_PCM_S16LE: case AV_CODEC_ID_PCM_S16BE:
        case AV_CODEC_ID_PCM_S24LE: case AV_CODEC_ID_PCM_S24BE:
        case AV_CODEC_ID_PCM_S32LE: case AV_CODEC_ID_PCM_S32BE:
        case AV_CODEC_ID_PCM_F32LE: case AV_CODEC_ID_PCM_F32BE:
            return 1;
        default:return 0;
    }
}
static AVCodecContext *adec, *aenc;
static AVAudioFifo *fifo;
static AVFrame *pcm, *chunk, *s16;
static int64_t audio_written;
static int prepared_sound;
static int64_t prepared_packets;
static int mux(AVPacket *pkt,AVStream *str,AVRational base);

static void close_audio(void){
    avcodec_free_context(&adec); avcodec_free_context(&aenc);
    av_frame_free(&pcm); av_frame_free(&chunk); av_frame_free(&s16);
    if(fifo) av_audio_fifo_free(fifo);
    av_frame_free(&planar);swr_free(&to_float);
}
static int audio_prepare(int profile) {
    int delivery=profile==3||profile==4;
    int channels=audio->codecpar->ch_layout.nb_channels;
    REQUIRE(channels==1 || channels==2,"Re-encoding audio requires mono or stereo input.");
    const AVCodec *d=avcodec_find_decoder(audio->codecpar->codec_id);
    if(delivery)REQUIRE(channels==2 && audio_unit.den==48000,
                      "Main delivery presets require 48 kHz stereo or a silent video.");
    const AVCodec *e=avcodec_find_encoder_by_name(delivery?"aac_at":"aac");
    REQUIRE(d && e,"No compatible audio decoder or AAC encoder.");
    adec=avcodec_alloc_context3(d); aenc=avcodec_alloc_context3(e);
    REQUIRE(adec && aenc,"Out of memory preparing AAC.");
    CHECK(avcodec_parameters_to_context(adec,audio->codecpar));
    adec->pkt_timebase=audio->time_base;
    CHECK(avcodec_open2(adec,d,NULL));
    aenc->sample_rate=audio_unit.den;
    aenc->sample_fmt=delivery?AV_SAMPLE_FMT_S16:AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&aenc->ch_layout,channels);
    aenc->bit_rate=delivery?(profile==3?192000:320000):(channels==1?128000:256000);
    if(delivery) CHECK(av_opt_set_int(aenc->priv_data,"aac_at_mode",0,0));
    aenc->time_base=audio_unit;
    aenc->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
    if(prepared_sound){
        // Blood still checks the original PCM and every selected boundary.
        // Only the AAC encoder changes. Explicit AAC-LC, 48 kHz stereo ASC.
        aenc->frame_size=1024;
        aenc->profile=AV_PROFILE_AAC_LOW;
        aenc->extradata=av_mallocz(2+AV_INPUT_BUFFER_PADDING_SIZE);
        REQUIRE(aenc->extradata,"No memory for AAC configuration.");
        aenc->extradata_size=2;
        aenc->extradata[0]=0x11;aenc->extradata[1]=0x90;
    }else CHECK(avcodec_open2(aenc,e,NULL));
    CHECK(avcodec_parameters_from_context(aout->codecpar,aenc));
    pcm=av_frame_alloc(); chunk=av_frame_alloc();
    fifo=av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP,channels,aenc->frame_size*2);
    REQUIRE(pcm && chunk && fifo,"Out of memory allocating AAC buffers.");
    if(prepared_sound)return 0;
    chunk->sample_rate=aenc->sample_rate;
    chunk->format=AV_SAMPLE_FMT_FLTP;
    if(delivery) {
        s16=av_frame_alloc();
        REQUIRE(s16,"Cannot allocate audio conversion frame.");
        s16->format=AV_SAMPLE_FMT_S16;
        s16->sample_rate=aenc->sample_rate;
        s16->nb_samples=aenc->frame_size;
        CHECK(av_channel_layout_copy(&s16->ch_layout,&aenc->ch_layout));
        CHECK(av_frame_get_buffer(s16,0));
    }
    CHECK(av_channel_layout_copy(&chunk->ch_layout,&aenc->ch_layout));
    chunk->nb_samples=aenc->frame_size;
    CHECK(av_frame_get_buffer(chunk,0));
    if(delivery){
        // AudioToolbox primes by 2112 samples. Round the lead-in up to a
        // complete AAC unit and give the extra silence negative timestamps.
        // The edit list discards the whole lead-in. This avoids an extra
        // 960 decoded tail samples for packet-aligned delivery timelines.
        int frame=aenc->frame_size;
        int pad=(frame-aenc->initial_padding%frame)%frame;
        if(pad){
            CHECK(av_samples_set_silence(chunk->extended_data,0,pad,channels,AV_SAMPLE_FMT_FLTP));
            REQUIRE(av_audio_fifo_write(fifo,(void **)chunk->extended_data,pad)==pad,"Cannot align audio.");
            audio_written=-pad;
            aout->codecpar->initial_padding+=pad;
        }
    }
    return 0;
}
static int audio_drain(void) {
    for(;;){
        int rc=avcodec_receive_packet(aenc,output);
        if(rc==AVERROR(EAGAIN)||rc==AVERROR_EOF)return 0;
        CHECK(rc);
        if(s16){
            // AudioToolbox can emit an extra zero-padded access unit.
            int64_t limit=av_rescale_q(planned,period,audio_unit);
            REQUIRE(output->pts!=AV_NOPTS_VALUE,"Missing audio encode timestamp.");
            if(output->pts>=limit){av_packet_unref(output);continue;}
            if(output->pts+output->duration>limit)output->duration=limit-output->pts;
        }
        CHECK(mux(output,aout,audio_unit));
    }
}
// Only one AAC access unit per CRC-free MPEG-4 ADTS packet. Strip the
// transport header before passing the payload to the MP4 interleaver.
static int sound_packet(void){
    uint8_t h[7];
    REQUIRE(fread(h,1,7,stdin)==7 && h[0]==255 && h[1]==0xf1 &&
            (h[2]&0xfd)==0x4c && (h[3]>>6)==2 && !(h[6]&3),
            "Expected a complete 48 kHz stereo AAC-LC access unit.");
    int n=(((h[3]&3)<<11)|(h[4]<<3)|(h[5]>>5))-7;
    REQUIRE(n>=1 && n<=1536,"Invalid stereo AAC payload size.");
    av_packet_unref(output);
    CHECK(av_new_packet(output,n));
    REQUIRE(fread(output->data,1,n,stdin)==(size_t)n,"Incomplete AAC payload.");
    output->duration=1024;
    output->pts=output->dts=prepared_packets++*1024;
    output->flags=AV_PKT_FLAG_KEY;
    CHECK(mux(output,aout,audio_unit));
    return 0;
}
static int audio_write(int samples) {
    if(prepared_sound){
        CHECK(av_audio_fifo_drain(fifo,samples));
        audio_written+=samples;
        return sound_packet();
    }
    chunk->nb_samples=aenc->frame_size;
    CHECK(av_frame_make_writable(chunk));
    REQUIRE(av_audio_fifo_read(fifo,(void **)chunk->extended_data,samples)==samples,"Incomplete PCM.");
    chunk->pts=audio_written;
    chunk->nb_samples=samples;
    AVFrame *frame=chunk;
    if(s16) {
        s16->nb_samples=aenc->frame_size;
        CHECK(av_frame_make_writable(s16));
        int16_t *dst=(int16_t *)s16->data[0];
        for(int k=0;k<2;k++) {
            float *src=(float *)chunk->extended_data[k];
            for(int i=0;i<samples;i++) {
                float x=src[i]*32768.0f;
                dst[2*i+k]=(int16_t)lrintf(fminf(32767.0f,fmaxf(-32768.0f,x)));
            }
        }
        s16->pts=chunk->pts;
        s16->nb_samples=samples;
        frame=s16;
    }
    CHECK(avcodec_send_frame(aenc,frame));
    audio_written+=samples;
    return audio_drain();
}
int32_t be_audio(int64_t first,int64_t last) {
    CHECK(avcodec_send_packet(adec,input));
    for(;;) {
        av_frame_unref(pcm);
        int rc=avcodec_receive_frame(adec,pcm);
        if(rc==AVERROR(EAGAIN) || rc==AVERROR_EOF)return 0;
        CHECK(rc);
        REQUIRE(pcm->ch_layout.nb_channels==aenc->ch_layout.nb_channels &&
                pcm->sample_rate==audio_unit.den && pcm->pts!=AV_NOPTS_VALUE,"Unsupported PCM layout or timing.");
        AVFrame *samples=pcm;
        if(pcm->format!=AV_SAMPLE_FMT_FLTP){
            if(!to_float){
                CHECK(swr_alloc_set_opts2(&to_float,&aenc->ch_layout,AV_SAMPLE_FMT_FLTP,pcm->sample_rate,
                    &pcm->ch_layout,pcm->format,pcm->sample_rate,0,NULL));
                CHECK(swr_init(to_float));
                planar=av_frame_alloc();
                REQUIRE(planar,"No memory for linear PCM conversion.");
            }
            av_frame_unref(planar);
            CHECK(av_channel_layout_copy(&planar->ch_layout,&aenc->ch_layout));
            planar->format=AV_SAMPLE_FMT_FLTP;planar->sample_rate=pcm->sample_rate;
            CHECK(swr_convert_frame(to_float,planar,pcm));
            REQUIRE(planar->nb_samples==pcm->nb_samples,"Sample count changed during PCM conversion.");
            samples=planar;
        }
        int64_t p=av_rescale_q(pcm->pts,audio->time_base,audio_unit);
        int64_t l=FFMAX(p,first),r=FFMIN(p+pcm->nb_samples,last);
        if(l>=r)continue;
        void *planes[2]={0};
        for(int k=0;k<pcm->ch_layout.nb_channels;k++)
            planes[k]=samples->extended_data[k]+(l-p)*sizeof(float);
        REQUIRE(av_audio_fifo_write(fifo,planes,(int)(r-l))==r-l,"AAC sample queue failed.");
        while(av_audio_fifo_size(fifo)>=aenc->frame_size) CHECK(audio_write(aenc->frame_size));
    }
}
static int audio_end(int64_t expected) {
    int n=av_audio_fifo_size(fifo);
    if(n)CHECK(audio_write(n));
    REQUIRE(audio_written==expected,"Unexpected decoded audio length.");
    if(prepared_sound){
        // Adobe writes one flush unit beyond the selected presentation.
        // The launcher checks and bounds both movie and track edit lists.
        REQUIRE(prepared_packets==(expected+1023)/1024,"The AAC clock is inconsistent.");
        CHECK(sound_packet());
        REQUIRE(fgetc(stdin)==EOF && !ferror(stdin),"Unexpected AAC duration.");
        return 0;
    }
    CHECK(avcodec_send_frame(aenc,NULL));
    return audio_drain();
}
