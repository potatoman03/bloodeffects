// A local source can be an ordinary MP4 without a saved edit map. It must
// cover exactly one self-contained mdat with no gaps, overlaps or trimmed
// media. Restrict the fast path to a simple set of understood boxes.
static int exact_children(Atom parent, const char *spec) {
    if(parent.bytes<8)return 0;
    uint32_t at=8;
    while(*spec){
        if(parent.bytes-at<8 || memcmp(parent.b+at+4,spec,4))return 0;
        uint32_t size=AV_RB32(parent.b+at);
        if(size<8 || size>parent.bytes-at)return 0;
        at+=size;
        spec+=4;
    }
    return at==parent.bytes;
}

static int only_movie_attributes(int fd) {
    char names[2048];
    ssize_t size=flistxattr(fd,names,sizeof names,0);
    if(size<0 || (size_t)size>sizeof names)return 0;
    for(size_t i=0;i<(size_t)size;){
        size_t len=strnlen(names+i,(size_t)size-i);
        if(len==(size_t)size-i)return 0;
        if(strcmp(names+i,MAP_NAME) && strcmp(names+i,"com.apple.provenance"))return 0;
        i+=len+1;
    }
    return 1;
}

static int basic_header(Atom moov,FileIndex *fi){
    Atom mv=find_atom(moov,"mvhd",0),user=find_atom(moov,"udta",0);
    const char *plain=audio?"mvhdtraktrak":"mvhdtrak";
    const char *with_user=audio?"mvhdtraktrakudta":"mvhdtrakudta";
    if(!exact_children(moov,user.b?with_user:plain) || mv.bytes!=108 || AV_RB32(mv.b+8))return 0;
    uint32_t timescale=AV_RB32(mv.b+20);
    fi->duration=AV_RB32(mv.b+24);
    if(!timescale || timescale>INT_MAX || !fi->duration ||
       av_compare_ts(fi->duration,(AVRational){1,(int)timescale},video->nb_frames,period))return 0;
    // Keep a conventional muxer version string only. Never silently copy
    // arbitrary captions, thumbnails, location data or chapters into the file.
    if(user.b){
        static const uint8_t header[]={
          0,0,0,0, 0,0,0,33, 'h','d','l','r', 0,0,0,0, 0,0,0,0, 'm','d','i','r','a','p','p','l',
          0,0,0,0,0,0,0,0,0
        };
        if(!exact_children(user,"meta") || user.bytes<89 || user.bytes>128 ||
           memcmp(user.b+16,header,sizeof header))return 0;
        uint32_t start=16+sizeof header;
        for(int i=0;i<3;i++,start+=8){
            const char *label=i==0?"ilst":i==1?"\251too":"data";
            if(AV_RB32(user.b+start)!=user.bytes-start || memcmp(user.b+start+4,label,4))return 0;
        }
        if(AV_RB32(user.b+start)!=1 || AV_RB32(user.b+start+4)!=0 ||
           memcmp(user.b+start+8,"Lavf",4))return 0;
        for(uint32_t i=start+12;i<user.bytes;i++)
            if(user.b[i]!='.' && (user.b[i]<'0'||user.b[i]>'9'))return 0;
    }
    return 1;
}

// Only support the common constant-duration version-zero headers and one
// implicit data reference. Verify movie, track, media and sample clocks.
static int track_header(const FileIndex *fi,Atom track,int sound,uint32_t count,
                        uint32_t delta,uint32_t lead,int wide){
    static const uint8_t self_contained[]={0,0,0,0,0,0,0,1,0,0,0,12,'u','r','l',' ',0,0,0,1};
    Atom tk=find_atom(track,"tkhd",0),media=find_atom(track,"mdia",0);
    Atom header=find_atom(media,"mdhd",0),minf=find_atom(media,"minf",0);
    Atom dinf=find_atom(minf,"dinf",0),dref=find_atom(dinf,"dref",0);
    Atom tables=find_atom(minf,"stbl",0),desc=find_atom(tables,"stsd",0);
    if(!exact_children(track,"tkhdedtsmdia") || !exact_children(find_atom(track,"edts",0),"elst") ||
       !exact_children(media,"mdhdhdlrminf") || !exact_children(minf,sound?"smhddinfstbl":"vmhddinfstbl") ||
       !exact_children(dinf,"dref") || dref.bytes!=8+sizeof self_contained ||
       memcmp(dref.b+8,self_contained,sizeof self_contained))return 0;
    if(tk.bytes!=92 || tk.b[8] || !(tk.b[11]&1) || AV_RB32(tk.b+28)!=fi->duration ||
       header.bytes!=32 || AV_RB32(header.b+8)!=0 ||
       AV_RB32(header.b+24)!=(uint64_t)delta*count || !delta || delta>INT_MAX)return 0;
    uint32_t timescale=AV_RB32(header.b+20);
    if(!timescale || timescale>INT_MAX || (sound && timescale!=48000) ||
       (uint64_t)delta*count<=lead ||
       av_compare_ts((int64_t)delta*count-lead,(AVRational){1,(int)timescale},video->nb_frames,period))return 0;
    if(desc.bytes<(sound?52:102) || AV_RB32(desc.b+8)!=0 || AV_RB32(desc.b+12)!=1 ||
       AV_RB32(desc.b+16)!=desc.bytes-16 || memcmp(desc.b+20,sound?"mp4a":"avc1",4) ||
       AV_RB16(desc.b+30)!=1)return 0;
    Atom extra={desc.b+(sound?44:94),desc.bytes-(sound?44:94)};
    if(sound){
        if(AV_RB16(desc.b+32)!=0 || (!exact_children(extra,"esdsbtrt") && !exact_children(extra,"esds")))return 0;
    }else{
        if(AV_RB16(desc.b+48)!=video->codecpar->width || AV_RB16(desc.b+50)!=video->codecpar->height)return 0;
        if(!exact_children(extra,"avcCcolrpaspbtrt") && !exact_children(extra,"avcCcolrbtrt") &&
           !exact_children(extra,"avcCpaspbtrt") && !exact_children(extra,"avcCbtrt") &&
           !exact_children(extra,"avcC"))return 0;
    }
    if(!sound)return exact_children(tables,wide?"stsdsttsstssstscstszco64":"stsdsttsstssstscstszstco");
    if(exact_children(tables,wide?"stsdsttsstscstszco64":"stsdsttsstscstszstco"))return 1;
    if(!exact_children(tables,wide?"stsdsttsstscstszco64sgpdsbgp":"stsdsttsstscstszstcosgpdsbgp"))return 0;
    Atom group=find_atom(tables,"sgpd",0),samples=find_atom(tables,"sbgp",0);
    return group.bytes==26 && samples.bytes==28 && AV_RB32(group.b+8)==0x01000000 &&
        !memcmp(group.b+12,"roll",4) && AV_RB32(group.b+16)==2 && AV_RB32(group.b+20)==1 &&
        AV_RB16(group.b+24)==0xffff && AV_RB32(samples.b+8)==0 && !memcmp(samples.b+12,"roll",4) &&
        AV_RB32(samples.b+16)==1 && AV_RB32(samples.b+20)==count && AV_RB32(samples.b+24)==1;
}

// A linear merge of the two original chunk tables proves that the full
// physical payload is claimed exactly once. Never infer coverage from totals.
static int all_bytes_used(const FileIndex *fi, Atom moov){
    struct Chunk {
        Atom offsets, sizes, layout;
        uint32_t chunks, groups, group, at, sample, stride, count;
    } c[2]={0};
    int tracks=audio?2:1;
    for(int i=0;i<tracks;i++){
        Atom track=find_atom(moov,"trak",i);
        Atom st=find_atom(find_atom(find_atom(track,"mdia",0),"minf",0),"stbl",0);
        c[i].offsets=find_atom(st,"co64",0);
        c[i].stride=c[i].offsets.b?8:4;
        if(!c[i].offsets.b)c[i].offsets=find_atom(st,"stco",0);
        c[i].sizes=find_atom(st,"stsz",0);
        c[i].layout=find_atom(st,"stsc",0);
        // These boxes and every run have been checked by reorder_samples.
        c[i].chunks=AV_RB32(c[i].offsets.b+12);
        c[i].count=AV_RB32(c[i].sizes.b+16);
        c[i].groups=AV_RB32(c[i].layout.b+12);
    }
    uint64_t pos=fi->media_start;
    while(pos<fi->media_stop && !interrupted){
        struct Chunk *hit=NULL;
        for(int i=0;i<tracks;i++){
            if(c[i].at==c[i].chunks)continue;
            const uint8_t *p=c[i].offsets.b+16+c[i].stride*c[i].at;
            uint64_t x=c[i].stride==8?AV_RB64(p):AV_RB32(p);
            if(x<pos || (x==pos && hit))return 0;
            if(x==pos)hit=c+i;
        }
        if(!hit)return 0;
        hit->at++;
        if(hit->group+1<hit->groups && AV_RB32(hit->layout.b+16+12*(hit->group+1))==hit->at)hit->group++;
        uint32_t n=AV_RB32(hit->layout.b+20+12*hit->group);
        if(!n || n>hit->count-hit->sample)return 0;
        while(n--){
            uint32_t bytes=AV_RB32(hit->sizes.b+20+4*hit->sample);
            if(!bytes || bytes>fi->media_stop-pos)return 0;
            pos+=bytes;
            hit->sample++;
        }
    }
    for(int i=0;i<tracks;i++)
        if(c[i].sample!=c[i].count || c[i].at!=c[i].chunks)return 0;
    return !interrupted && pos==fi->media_stop;
}
