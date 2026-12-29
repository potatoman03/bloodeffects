// Retain just the current MP4 index and its successor during a handoff.
// Matching decoder configuration guards against new parameter sets, format
// changes and orientation discontinuities across independently shot clips.
static int matching_track(const AVStream *a, const AVStream *b) {
    if(!a || !b) return a==b;
    const AVCodecParameters *x=a->codecpar,*y=b->codecpar;
    if(x->codec_type!=y->codec_type || x->codec_id!=y->codec_id || x->codec_tag!=y->codec_tag)return 0;
    // A QuickTime PCM track normally has no codec initialization blob.
    // Check its actual storage layout before reusing the decoder. Compressed
    // tracks must still carry matching parameter sets on every handoff.
    if(x->codec_type==AVMEDIA_TYPE_AUDIO && pcm_codec(x->codec_id) &&
       !x->extradata_size && !y->extradata_size) {
        return x->sample_rate==y->sample_rate && x->format==y->format &&
            x->bits_per_coded_sample==y->bits_per_coded_sample &&
            x->bits_per_raw_sample==y->bits_per_raw_sample && x->block_align==y->block_align &&
            !av_cmp_q(a->time_base,b->time_base) &&
            !av_channel_layout_compare(&x->ch_layout,&y->ch_layout);
    }
    if(x->extradata_size<=0 || x->extradata_size!=y->extradata_size ||
        !x->extradata || !y->extradata || memcmp(x->extradata,y->extradata,x->extradata_size))return 0;
    if(x->codec_type==AVMEDIA_TYPE_AUDIO)
        return x->sample_rate==y->sample_rate && !av_channel_layout_compare(&x->ch_layout,&y->ch_layout);
    return x->width==y->width && x->height==y->height &&
        !av_cmp_q(a->time_base,b->time_base) &&
        !av_packet_side_data_get(x->coded_side_data,x->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX) &&
        !av_packet_side_data_get(y->coded_side_data,y->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
}

// MOV may expose the channel count before the channel order is known.
// Accept an unspecified layout only for a fixed stereo AAC-LC description,
// after inspection of the first track has confirmed both FL and FR.
static int known_stereo(const AVStream *old,const AVStream *next){
    if(!old || !next)return 0;
    const AVCodecParameters *a=old->codecpar,*b=next->codecpar;
    if(a->codec_id!=AV_CODEC_ID_AAC || b->codec_id!=AV_CODEC_ID_AAC ||
       a->codec_tag!=MKTAG('m','p','4','a') || b->codec_tag!=a->codec_tag ||
       a->nb_coded_side_data || b->nb_coded_side_data ||
       a->ch_layout.order!=AV_CHANNEL_ORDER_NATIVE || a->ch_layout.nb_channels!=2 ||
       a->ch_layout.u.mask!=AV_CH_LAYOUT_STEREO || b->ch_layout.order!=AV_CHANNEL_ORDER_UNSPEC ||
       b->ch_layout.nb_channels!=2 || a->sample_rate!=b->sample_rate ||
       !a->extradata || !b->extradata || b->extradata_size!=a->extradata_size ||
       (b->extradata_size!=2 && b->extradata_size!=5) ||
       memcmp(a->extradata,b->extradata,b->extradata_size))return 0;
    const uint8_t *asc=b->extradata;
    if(b->extradata_size==5 && (asc[2]!=0x56 || asc[3]!=0xe5 || asc[4]!=0))return 0;
    return (a->sample_rate==48000 && AV_RB16(asc)==0x1190) ||
           (a->sample_rate==44100 && AV_RB16(asc)==0x1210);
}

int32_t be_chain(const char *path,size_t n,Info *info) {
    if(interrupted)return problem("Cancelled",AVERROR_EXIT);
    // Submit the old file's last group before switching demuxers. The
    // workers own their AVPacket references, codec sessions, and clocks.
    // Only the reader accesses the original index or parameter-set pointers.
    // Continue to enforce the fixed window and publish in edit order.
    if(fresh.ready){ CHECK(be_seal()); }
    if(fresh.ready || bridge_active){
        REQUIRE(in && in->url && path_still_matches(in->url,&opened_stat),
                "Source changed while rendering.");
    }
    uint64_t before=fresh_clock();
    AVFormatContext *old=in;
    AVStream *v=video,*a=audio;
    AVRational previous=period;
    in=NULL;video=audio=NULL;
    if(input)av_packet_unref(input);
    int rc=be_open(path,n,info);
    // Premiere supplies the mix for the whole edit. Keep the native
    // transport video-only even when a new input has an audio track.
    if(rc>=0 && bridge_active)audio=NULL;
    // The first open of each encoded track has gone through libavformat's
    // stream discovery. Apply the same normalization before comparing MPEG
    // channel layouts and codec metadata on the next source.
    uint64_t opened=fresh_clock();
    int shortcut=0;
    int stereo=rc>=0 && fresh.ready && old && known_stereo(a,audio);
    if(rc>=0 && out && fresh.ready && old && matching_track(v,video) &&
            (stereo || matching_track(a,audio)) &&
            (!audio || (audio->codecpar->codec_id==AV_CODEC_ID_AAC &&
            audio->codecpar->nb_coded_side_data==0)) &&
            !av_cmp_q(previous,period) && accept_hints(video)){
        if(stereo)audio->codecpar->ch_layout=(AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
        apply_hints(video->codecpar);
        shortcut=1;
    }else if(rc>=0 && out && (encoder || smart || fresh.ready)) {
        rc=inspect_tracks();
        if(rc<0) problem("Cannot analyze the next input",rc);
    }
    if(rc>=0 && old && (av_cmp_q(previous,period) || !matching_track(v,video) || !matching_track(a,audio))) {
        fprintf(stderr,"Source configuration changed. Match the frame rate, dimensions, H.264 or HEVC parameter sets and AAC format first.\n");
        rc=-1;
    }
    uint64_t probed=fresh_clock();
    close_source(&old);
    if(fresh.timing){
        fprintf(stderr,"Asset open %.4f, inspect %.4f, release %.4f, matching %d.\n",
            (opened-before)*1e-9,(probed-opened)*1e-9,(fresh_clock()-probed)*1e-9,shortcut);
    }
    if(rc<0)return rc;
    if(out && fresh.ready){
        REQUIRE(video->codecpar->video_delay==fresh.delay,"Different frame reordering across source files.");
        CHECK(fresh_source(video->codecpar));
    }
    if(out && smart) {
        REQUIRE(!video->codecpar->video_delay,"Reordered input cannot be selectively encoded.");
    }
    return 0;
}
