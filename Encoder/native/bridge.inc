// BAV1 sends in presentation order. BAV2 sends in decode order with
// explicit presentation stamps and a fixed two-frame decode lead, bounded
// by the clip length. Both use network byte order.
// It has no path field. Premiere alone creates and commits the user's MP4.
// The OS pipe supplies backpressure so memory stays independent of duration.
static int bridge_active;
static int bridge_send(const void *data,size_t n){
    const uint8_t *p=data;
    while(n){
        REQUIRE(!interrupted,"Cancelled native video.");
        ssize_t sent=write(STDOUT_FILENO,p,n);
        if(sent<0 && errno==EINTR)continue;
        REQUIRE(sent>0,"Premiere closed its video pipe.");
        p+=sent;n-=(size_t)sent;
    }
    return 0;
}
static int bridge_header(const AVCodecParameters *v){
    REQUIRE(v->extradata && v->extradata_size>10 && v->extradata_size<=131072,
            "Unexpected native AVC description.");
    uint8_t data[32]={'B','A','V','1'};
    if(bridge_active==2)data[3]='2';
    AV_WB32(data+4,v->width);AV_WB32(data+8,v->height);
    AV_WB32(data+12,period.den);AV_WB32(data+16,period.num);
    AV_WB32(data+20,planned);AV_WB32(data+24,v->bit_rate/1000000);
    AV_WB32(data+28,v->extradata_size);
    CHECK(bridge_send(data,sizeof data));
    return bridge_send(v->extradata,(size_t)v->extradata_size);
}
// Convert the worker's single SPS and PPS to the avcC description used
// by the native writer. Every later repeated parameter set is rechecked.
static SpliceConfig bridge_config;
static int bridge_match_header(AVCodecParameters *v){
    const uint8_t *p=v->extradata,*nal=NULL;
    REQUIRE(p && v->extradata_size>=10 && v->extradata_size<131072 && p[0]==0,
            "Expected an Annex B configuration from the match encoder.");
    size_t n=v->extradata_size,len;
    SpliceConfig c={0};
    while(n){
        REQUIRE(splice_next_nal(&p,&n,&nal,&len)==1 && len && len<=65535,
                "Malformed match configuration.");
        if((nal[0]&31)==7 && !c.sps){c.sps=nal;c.sps_size=len;}
        else if((nal[0]&31)==8 && !c.pps){c.pps=nal;c.pps_size=len;}
        else REQUIRE(0,"Expected a single SPS and PPS.");
    }
    REQUIRE(c.sps_size>=4 && c.pps_size>=2 && c.sps[1]==77,"Expected Main profile sample description.");
    size_t size=11+c.sps_size+c.pps_size;
    uint8_t *desc=av_mallocz(size+AV_INPUT_BUFFER_PADDING_SIZE);
    REQUIRE(desc,"Cannot allocate the AVC sample description.");
    desc[0]=1;memcpy(desc+1,c.sps+1,3);desc[4]=255;desc[5]=225;
    AV_WB16(desc+6,c.sps_size);memcpy(desc+8,c.sps,c.sps_size);
    desc[8+c.sps_size]=1;AV_WB16(desc+9+c.sps_size,c.pps_size);
    memcpy(desc+11+c.sps_size,c.pps,c.pps_size);
    av_freep(&v->extradata);
    v->extradata=desc;v->extradata_size=(int)size;
    CHECK(splice_parse_avcc(desc,size,&bridge_config));
    return bridge_header(v);
}
static int bridge_packet(const AVPacket *pkt,int64_t frame){
    REQUIRE(frame>=0 && frame<=planned && (!pkt || (pkt->size>=5 && pkt->size<=(32<<20))),
            "Invalid picture at native transport.");
    uint8_t data[12];
    AV_WB32(data,frame);
    AV_WB32(data+4,pkt?!!(pkt->flags&AV_PKT_FLAG_KEY):2);
    AV_WB32(data+8,pkt?pkt->size:0);
    CHECK(bridge_send(data,sizeof data));
    if(pkt)CHECK(bridge_send(pkt->data,pkt->size));
    return 0;
}
