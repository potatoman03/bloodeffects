// Decode only complete, closed groups touched by an edit. AVCodec returns
// pictures in presentation order while compressed samples arrive in DTS order.
static int read_access_unit(int64_t through) {
    AVPacket *p=job.packet;
    AVStream *s=job.video;
    REQUIRE(job.incoming<through && through<=job.total,"Read past the current independent group");
    if(indexed_read(p,job.incoming)<0)return -1;
    REQUIRE(p->stream_index==s->index && p->pts!=AV_NOPTS_VALUE && p->dts!=AV_NOPTS_VALUE &&
            av_compare_ts(p->duration,s->time_base,1,job.period)==0 &&
            av_compare_ts(p->dts,s->time_base,job.incoming-job.delay,job.period)==0,
            "The reordered movie has a variable or discontinuous video clock");
    int64_t pts=av_rescale_q(p->pts,s->time_base,job.period);
    int key=!!(p->flags&AV_PKT_FLAG_KEY);
    REQUIRE(indexed_key(job.incoming)==key && check_insert(p,job.need_idr) &&
            av_compare_ts(p->pts,s->time_base,pts,job.period)==0 &&
            accept_picture(&job.read_order,pts,job.incoming-job.delay,through,key),
            "A source picture crosses a closed boundary or has an invalid AVC sample");
    job.need_idr=0;
    job.incoming++;
    return 0;
}

static int decoded_in_order(void){
    while(!cancelled){
        int r=avcodec_receive_frame(job.decoder,job.decoded);
        if(!r){
            const AVFrame *f=job.decoded;
            REQUIRE(f->best_effort_timestamp!=AV_NOPTS_VALUE && !(f->flags&AV_FRAME_FLAG_CORRUPT) &&
                !av_compare_ts(f->best_effort_timestamp,job.video->time_base,job.at,job.period),
                "Decoder omitted or duplicated a reordered frame");
            return 0;
        }
        if(r!=AVERROR(EAGAIN) || job.flushed)return reject("Reordered decoder ended early",r);
        if(job.incoming==job.through){
            CHECK(avcodec_send_packet(job.decoder,NULL),"Cannot flush the final source pictures");
            job.flushed=1;
        }else{
            if(read_access_unit(job.through)<0)return -1;
            CHECK(avcodec_send_packet(job.decoder,job.packet),"Could not decode the source picture");
            av_packet_unref(job.packet);
        }
    }
    return reject("Cancelled",AVERROR_EXIT);
}

static int reordered_picture(int mode,int64_t until){
    if(mode==0){
        REQUIRE(!job.decoder && !job.encoder && job.at==job.written && job.incoming==job.at,
            "Cannot copy packets inside a reordered codec group");
        if(read_access_unit(until)<0)return -1;
        AVPacket *p=job.packet;
        int64_t pts=av_rescale_q(p->pts,job.video->time_base,job.period);
        REQUIRE(accept_picture(&job.write_order,pts,job.written-job.delay,until,!!(p->flags&AV_PKT_FLAG_KEY)),
            "Unexpected order at a compressed join");
        if(mux(p,job.video->time_base)<0)return -1;
        job.written++;
        job.copied++;
    }else{
        REQUIRE(job.decoder && job.encoder && job.at<job.through && until<=job.through,"Invalid reordered edit interval");
        if(decoded_in_order()<0 || draw(mode)<0)return -1;
        av_frame_unref(job.decoded);
    }
    job.at++;
    if(job.progress && (job.at%30==0 || job.at==job.total))
        fprintf(stderr,"progress %"PRId64" %"PRId64"\n",job.at,job.total);
    return 0;
}

static int finish_reordered_group(void){
    REQUIRE(job.decoder && job.through==job.at && job.incoming==job.at && closed_window(&job.read_order,job.at),
            "Incomplete source picture group");
    if(!job.flushed)CHECK(avcodec_send_packet(job.decoder,NULL),"Could not finish reordered input");
    REQUIRE(avcodec_receive_frame(job.decoder,job.decoded)==AVERROR_EOF,"Unexpected trailing decoded picture");
    return 0;
}
