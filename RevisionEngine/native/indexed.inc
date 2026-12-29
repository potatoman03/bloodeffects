/* Constant-frame-rate avc1 with reorder. Preserve the original audio track,
 * including AAC priming, the last packet beyond the edit and roll metadata.
 * The demuxer's visible packet list alone can omit media used by AVFoundation.
 * Accept a single, self-contained mdat. Rebuild the video sample tables and
 * update only the chunk positions in the audio track. No QuickTime fragments.
 */
typedef struct {
    uint64_t offset;
    uint32_t size;
    uint32_t first;
} Chunk;

static struct {
    int input, local, wide, awidth;
    Box root,path[5],format,times,audio_offsets;
    uint8_t *keys,*scratch;
    uint32_t *cts;
    Chunk *video,*audio;
    uint32_t audio_count,next_audio,step,audio_samples;
    uint64_t begin,end,mdat,append,written,cleared,changed,ftyp;
    int64_t next;
    char *directory;
    int made;
} indexed={.input=-1};

static void indexed_free(void){
    if(indexed.input>=0)close(indexed.input);
    if(indexed.made)rmdir(indexed.directory);
    free(indexed.directory);
    av_free(indexed.root.data);
    av_free(indexed.keys);
    av_free(indexed.cts);
    av_free(indexed.video);
    av_free(indexed.audio);
    av_free(indexed.scratch);
    indexed.input=-1;
}
#define IDX(test) do { if(!(test)) { \
    if(getenv("BLOOD_TRACE_LAYOUT"))fprintf(stderr,"Index check failed at %d.\n",__LINE__); \
    return 0; } }while(0)

static int read_container(uint64_t length){
    IDX(length>32 && length<=INT64_MAX && job.total<=500000 &&
        job.video->index==0 && (!job.audio || job.audio->index==1));
    for(uint64_t pos=0;pos<length;){
        uint8_t head[16];
        IDX(length-pos>=8 && read_at(indexed.input,head,8,pos));
        uint64_t size=AV_RB32(head);
        int wide=size==1;
        if(wide){
            IDX(length-pos>=16 && read_at(indexed.input,head+8,8,pos+8));
            size=AV_RB64(head+8);
        }
        IDX(size>=(wide?16u:8u) && size<=length-pos);
        if(!memcmp(head+4,"ftyp",4)){
            IDX(!pos && !wide && size>=16 && size<=4096);
            indexed.ftyp=size;
        }else if(!memcmp(head+4,"mdat",4)){
            IDX(!indexed.begin && pos>0);
            indexed.mdat=pos;
            indexed.wide=wide;
            indexed.begin=pos+(wide?16:8);
            indexed.end=indexed.append=pos+size;
        }else if(!memcmp(head+4,"moov",4)){
            IDX(!wide && !indexed.root.n && size<=32*1024*1024);
            indexed.root=(Box){av_malloc(size),(uint32_t)size};
            IDX(indexed.root.data && read_at(indexed.input,indexed.root.data,size,pos));
        }else IDX(!memcmp(head+4,"free",4) || !memcmp(head+4,"skip",4) || !memcmp(head+4,"uuid",4));
        pos+=size;
    }
    Box root=indexed.root;
    IDX(indexed.ftyp && indexed.begin && root.n && !child_box(root,"mvex",0).n &&
        child_box(root,"mvhd",0).n && !child_box(root,"trak",job.audio?2:1).n);
    indexed.path[0]=root;
    const char *names[]={"trak","mdia","minf","stbl"};
    for(int i=0;i<4;i++){
        indexed.path[i+1]=child_box(indexed.path[i],names[i],0);
        IDX(indexed.path[i+1].n);
    }
    Box handler=child_box(indexed.path[2],"hdlr",0);
    IDX(handler.n>=20 && !memcmp(handler.data+16,"vide",4));
    Box header=child_box(indexed.path[2],"mdhd",0);
    IDX(header.n>=32 && !AV_RB32(header.data+8) && job.video->time_base.num==1 &&
        AV_RB32(header.data+20)==(uint32_t)job.video->time_base.den);
    return 1;
}

static int indexed_chunks(Box table,int video){
    Box fmt=child_box(table,"stsd",0);
    Box sizes=child_box(table,"stsz",0),mapping=child_box(table,"stsc",0);
    Box offsets=child_box(table,"stco",0),large=child_box(table,"co64",0);
    IDX(fmt.n>=24 && !AV_RB32(fmt.data+8) && AV_RB32(fmt.data+12)==1 &&
        AV_RB32(fmt.data+16)==fmt.n-16 && !memcmp(fmt.data+20,video?"avc1":"mp4a",4));
    IDX((!offsets.n)!=(!large.n));
    int width=large.n?8:4;
    if(width==8)offsets=large;
    IDX(offsets.n>=16 && mapping.n>=28 && sizes.n>=20 && !AV_RB32(offsets.data+8) &&
        !AV_RB32(mapping.data+8) && !AV_RB32(sizes.data+8) && !AV_RB32(sizes.data+12));
    uint32_t chunks=AV_RB32(offsets.data+12),runs=AV_RB32(mapping.data+12);
    uint32_t samples=AV_RB32(sizes.data+16);
    IDX(samples && samples<=2000000 && chunks && chunks<=samples && runs && runs<=chunks &&
        sizes.n==20+4*samples && offsets.n==16+width*chunks && mapping.n==16+12*runs &&
        AV_RB32(mapping.data+16)==1);
    if(video){
        IDX(samples==job.total);
        indexed.format=fmt;
        indexed.video=av_calloc(samples,sizeof(Chunk));
        IDX(indexed.video);
    }else{
        IDX(job.audio && samples==job.audio->nb_frames);
        indexed.audio=av_calloc(chunks,sizeof(Chunk));
        IDX(indexed.audio);
        indexed.audio_count=chunks;
        indexed.audio_samples=samples;
        indexed.awidth=width;
        indexed.audio_offsets=offsets;
    }
    uint32_t run=0,at=0;
    for(uint32_t j=0;j<chunks;j++){
        uint8_t *off=offsets.data+16+j*width;
        uint64_t pos=width==4?AV_RB32(off):AV_RB64(off);
        IDX(pos>=indexed.begin && pos<indexed.end);
        if(run+1<runs && AV_RB32(mapping.data+16+12*(run+1))==j+1)run++;
        const uint8_t *m=mapping.data+16+12*run;
        uint32_t count=AV_RB32(m+4);
        IDX(AV_RB32(m)<=j+1 && (run+1==runs || AV_RB32(m+12)>j+1) &&
            AV_RB32(m+8)==1 && count && count<=samples-at);
        uint64_t start=pos;
        for(uint32_t k=0;k<count;k++){
            uint32_t n=AV_RB32(sizes.data+20+4*at);
            IDX(n>0 && n<=(32u<<20) && n<=indexed.end-pos);
            if(video){
                const AVIndexEntry *e=avformat_index_get_entry(job.video,(int)at);
                IDX(e && e->pos>=0 && (uint64_t)e->pos==pos && e->size==(int)n);
                indexed.video[at]=(Chunk){pos,n,at};
            }
            pos+=n;
            at++;
        }
        if(!video){
            IDX(pos-start<=UINT32_MAX);
            indexed.audio[j]=(Chunk){start,(uint32_t)(pos-start),at-count};
        }
    }
    IDX(at==samples && run+1==runs);
    return 1;
}

static int index_video_clock(Box table){
    Box times=child_box(table,"stts",0),keys=child_box(table,"stss",0),cts=child_box(table,"ctts",0);
    Box edit=child_box(child_box(indexed.path[1],"edts",0),"elst",0);
    uint32_t total=(uint32_t)job.total;
    IDX(times.n==24 && AV_RB32(times.data+12)==1 && AV_RB32(times.data+16)==total);
    indexed.times=times;
    indexed.step=AV_RB32(times.data+20);
    IDX(indexed.step && indexed.step<=UINT32_MAX/66 &&
        !av_compare_ts(indexed.step,job.video->time_base,1,job.period) &&
        edit.n==28 && !AV_RB32(edit.data+8) && AV_RB32(edit.data+12)==1 &&
        AV_RB32(edit.data+20)==indexed.step*2 && AV_RB32(edit.data+24)==65536);
    IDX(keys.n>=20 && !AV_RB32(keys.data+8) && (keys.n-16)%4==0 &&
        AV_RB32(keys.data+12)==(keys.n-16)/4);
    indexed.keys=av_calloc(total,1);
    indexed.cts=av_calloc(total,sizeof(uint32_t));
    IDX(indexed.keys && indexed.cts);
    uint32_t last=0;
    for(uint32_t i=16;i<keys.n;i+=4){
        uint32_t k=AV_RB32(keys.data+i);
        IDX(k>last && k<=total);
        indexed.keys[k-1]=1;
        last=k;
    }
    IDX(cts.n>=24 && !AV_RB32(cts.data+8) && (cts.n-16)%8==0 &&
        AV_RB32(cts.data+12)==(cts.n-16)/8);
    uint32_t at=0;
    Presentation window={0};
    for(uint32_t i=16;i<cts.n;i+=8){
        uint32_t count=AV_RB32(cts.data+i),offset=AV_RB32(cts.data+i+4);
        IDX(count && count<=total-at && !(offset%indexed.step));
        for(uint32_t j=0;j<count;j++){
            int64_t dts=(int64_t)at-job.delay,pts=dts+offset/indexed.step;
            int k=indexed.keys[at];
            IDX(indexed_key(at)==k && accept_picture(&window,pts,dts,total,k));
            indexed.cts[at++]=offset;
        }
    }
    IDX(at==total && closed_window(&window,total));
    // Rebuilding the video table must not drop operative boxes.
    uint32_t pos=8;
    while(pos<table.n){
        IDX(table.n-pos>=8);
        uint32_t n=AV_RB32(table.data+pos);
        IDX(n>=8 && n<=table.n-pos);
        const char *allowed[]={"stsd","stts","stsc","stco","co64","stsz","stss","ctts","skip","free"};
        int ok=0;
        for(size_t j=0;j<sizeof allowed/sizeof *allowed;j++)
            if(!memcmp(table.data+pos+4,allowed[j],4))ok++;
        IDX(ok==1);
        pos+=n;
    }
    return 1;
}

static int chunk_cmp(const void *a,const void *b){
    uint64_t x=((const Chunk *)a)->offset,y=((const Chunk *)b)->offset;
    return (x>y)-(x<y);
}

static int indexed_extents(int local_only){
    // No payload may alias another track. For a clone, no unknown payload
    // may survive in gaps. This also admits an earlier zero-cleared edit.
    size_t n=(size_t)job.total+indexed.audio_count;
    Chunk *ordered=av_malloc_array(n,sizeof(Chunk));
    if(!ordered)return 0;
    memcpy(ordered,indexed.video,job.total*sizeof(Chunk));
    if(indexed.audio_count)
        memcpy(ordered+job.total,indexed.audio,indexed.audio_count*sizeof(Chunk));
    qsort(ordered,n,sizeof(Chunk),chunk_cmp);
    int valid=1;
    uint64_t pos=indexed.begin;
    for(size_t i=0;i<=n && valid;i++){
        uint64_t offset=i<n?ordered[i].offset:indexed.end;
        if(offset<pos || cancelled){valid=0;break;}
        while(local_only && valid && offset>pos){
            size_t part=FFMIN(offset-pos,262144u);
            if(!read_at(indexed.input,indexed.scratch,part,pos)){valid=0;break;}
            for(size_t j=0;j<part;j++)if(indexed.scratch[j]){valid=0;break;}
            pos+=part;
        }
        if(i<n)pos=offset+ordered[i].size;
    }
    av_free(ordered);
    return valid;
}

static int indexed_metadata(const char *input){
    indexed.input=open(input,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    struct stat st;
    IDX(indexed.input>=0 && !fstat(indexed.input,&st) && S_ISREG(st.st_mode) &&
        same_master(&st,&job.identity) && st.st_size>0);
    indexed.scratch=av_malloc(262144);
    IDX(indexed.scratch && read_container((uint64_t)st.st_size));
    Box video=indexed.path[4];
    IDX(indexed_chunks(video,1) && index_video_clock(video));
    if(job.audio){
        Box track=child_box(indexed.root,"trak",1);
        Box media=child_box(track,"mdia",0),handler=child_box(media,"hdlr",0);
        Box audio=child_box(child_box(media,"minf",0),"stbl",0);
        IDX(handler.n>=20 && !memcmp(handler.data+16,"soun",4) && audio.n &&
            job.audio->codecpar->sample_rate>0 && indexed_chunks(audio,0));
        // One constant-size AAC-LC frame per sample, with an optional short
        // final duration. Retain all edit, grouping and description boxes.
        Box times=child_box(audio,"stts",0);
        IDX((times.n==24 || times.n==32) && AV_RB32(times.data+12)==(times.n-16)/8 &&
            AV_RB32(times.data+16)+(times.n==32)==indexed.audio_samples &&
            AV_RB32(times.data+20)==1024 && (times.n==24 ||
             (AV_RB32(times.data+24)==1 && AV_RB32(times.data+28)>0 && AV_RB32(times.data+28)<=1024)));
        IDX(!child_box(audio,"saio",0).n && !child_box(audio,"senc",0).n && !child_box(audio,"saiz",0).n);
    }
    return 1;
}
#undef IDX

static int indexed_blank(uint64_t offset,uint64_t size){
    static const uint8_t zero[65536]={0};
    while(size){
        size_t part=FFMIN(size,sizeof zero);
        if(!write_at(zero,part,offset))return 0;
        size-=part;
        offset+=part;
    }
    return 1;
}
static int indexed_clone(const char *input,const char *output){
    uint64_t gap=indexed.mdat-indexed.ftyp;
    if((gap && gap<8) || gap>64*1024*1024)return 0;
    if(asprintf(&indexed.directory,"%s.revision.XXXXXX",output)<0 || !mkdtemp(indexed.directory))return 0;
    indexed.made=1;
    char *path=NULL;
    if(asprintf(&path,"%s/working.mp4",indexed.directory)<0)return 0;
    if(cancelled || clonefile(input,path,CLONE_NOFOLLOW)){free(path);return 0;}
    int fd=open(path,O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    struct stat st;
    if(fd<0 || fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_dev!=job.identity.st_dev ||
       st.st_ino==job.identity.st_ino || st.st_size!=job.identity.st_size || fchmod(fd,0600) ||
       (fremovexattr(fd,"local.bloodencoder.edit-map-v1",0) && errno!=ENOATTR) ||
       !same_file(job.in,&job.identity)){
        if(fd>=0)close(fd);
        unlink(path);free(path);return 0;
    }
    job.staged=1;job.temp=path;job.fd=fd;
    indexed.local=1;
    // The new moov will follow mdat. Clear the old moov, any padding and
    // top-level XMP instead of leaving an obsolete or competing index.
    if(gap){
        uint8_t head[8];
        AV_WB32(head,(uint32_t)gap);
        memcpy(head+4,"free",4);
        REQUIRE(write_at(head,8,indexed.ftyp) && indexed_blank(indexed.ftyp+8,gap-8),
                "Cannot clear the original index");
    }
    return 1;
}
static int indexed_open(const char *input,const char *output,int use_local,int strict){
    REQUIRE(indexed_metadata(input) && indexed_extents(0),
        "Unsupported or inconsistent reordered MP4 sample layout. Use a full export");
    job.need_idr=1;
    if(use_local){
        int r=indexed_extents(1)?indexed_clone(input,output):0;
        if(r)return r<0?-1:0;
        REQUIRE(!strict && !cancelled,"Cannot create this local revision");
        fprintf(stderr,"Local revision not available. Writing a sequential MP4.\n");
    }
    REQUIRE(asprintf(&job.temp,"%s.blood-XXXXXX",output)>0,"Cannot allocate temporary name");
    job.fd=mkstemp(job.temp);
    if(job.fd<0)return reject("Cannot stage a sequential revision",AVERROR(errno));
    job.staged=1;
    indexed.mdat=indexed.ftyp;
    indexed.wide=1;
    indexed.append=indexed.mdat+16;
    uint8_t head[16]={0,0,0,1,'m','d','a','t'};
    REQUIRE(read_at(indexed.input,indexed.scratch,indexed.ftyp,0) &&
            write_at(indexed.scratch,indexed.ftyp,0) && write_at(head,16,indexed.mdat),
            "Cannot initialize the revised MP4");
    return 0;
}

// Copy complete chunks, including packets outside the presentation edit.
// Their existing stsd, stsz, stts, stsc, elst and grouping data stay intact.
static int indexed_sound(int64_t before){
    if(indexed.local || !job.audio)return 0;
    AVRational tb={1,job.audio->codecpar->sample_rate};
    while(indexed.next_audio<indexed.audio_count){
        uint32_t n=indexed.next_audio;
        Chunk block=indexed.audio[n];
        if(before<job.total && av_compare_ts((int64_t)block.first*1024,tb,before,job.period)>0)break;
        uint8_t *off=indexed.audio_offsets.data+16+n*indexed.awidth;
        if(indexed.awidth==4){
            REQUIRE(indexed.append<=UINT32_MAX,"AAC offset exceeds 32 bits. Use a lower bitrate or a full render");
            AV_WB32(off,(uint32_t)indexed.append);
        }else AV_WB64(off,indexed.append);
        while(block.size){
            uint32_t part=FFMIN(block.size,262144u);
            REQUIRE(read_at(indexed.input,indexed.scratch,part,block.offset) &&
                    write_at(indexed.scratch,part,indexed.append),"Cannot preserve an audio chunk");
            block.offset+=part;
            block.size-=part;
            indexed.append+=part;
        }
        indexed.next_audio++;
    }
    return 0;
}

static int indexed_read(AVPacket *p,int64_t index){
    REQUIRE(index>=0 && index<job.total && !cancelled,"Input sample out of range");
    av_packet_unref(p);
    Chunk source=indexed.video[index];
    CHECK(av_new_packet(p,(int)source.size),"Cannot allocate a compressed picture");
    REQUIRE(read_at(indexed.input,p->data,source.size,source.offset),"Cannot read a source picture");
    p->stream_index=job.video->index;
    p->pos=(int64_t)source.offset;
    p->flags=indexed.keys[index]?AV_PKT_FLAG_KEY:0;
    p->duration=indexed.step;
    p->dts=(index-job.delay)*indexed.step;
    p->pts=p->dts+indexed.cts[index];
    p->time_base=job.video->time_base;
    return 0;
}
static int indexed_video(AVPacket *p,AVRational tb){
    int64_t i=indexed.next;
    int encoded=!!job.encoder;
    REQUIRE(i>=0 && i<job.total && p->stream_index==job.video->index && p->size>0 &&
        p->size<=(32<<20) && av_compare_ts(p->duration,tb,1,job.period)==0 &&
        av_compare_ts(p->dts,tb,i-job.delay,job.period)==0 && p->pts>=p->dts,
        "Unexpected DTS during indexed write");
    int64_t ct=av_rescale_q(p->pts-p->dts,tb,job.video->time_base);
    REQUIRE(ct>=0 && ct<=UINT32_MAX && !(ct%indexed.step),"Invalid composition offset");
    if(indexed_sound(i)<0)return -1;
    Chunk old=indexed.video[i];
    uint32_t count=(uint32_t)p->size;
    uint64_t dest=indexed.append;
    if(indexed.local){
        REQUIRE(encoded,"An unchanged packet entered the clone encoder");
        uint32_t used=count<=old.size?count:0;
        if(used)dest=old.offset;
        else indexed.append+=count;
        REQUIRE(indexed_blank(old.offset+used,old.size-used),"Cannot clear the old picture");
        indexed.cleared+=old.size-used;
    }else indexed.append+=count;
    REQUIRE(write_at(p->data,count,dest),"Cannot write a video sample");
    indexed.video[i]=(Chunk){dest,count,(uint32_t)i};
    indexed.keys[i]=!!(p->flags&AV_PKT_FLAG_KEY);
    indexed.cts[i]=(uint32_t)ct;
    indexed.written+=count;
    if(encoded)indexed.changed+=count;
    indexed.next++;
    av_packet_unref(p);
    return 0;
}

static uint8_t *indexed_box(uint8_t *p,const char *kind,uint32_t size,uint32_t count){
    AV_WB32(p,size);
    memcpy(p+4,kind,4);
    AV_WB32(p+8,0);
    AV_WB32(p+12,count);
    return p+16;
}

static int indexed_finish(void){
    REQUIRE(indexed.next==job.total && indexed.keys[0],"Missing video samples");
    if(indexed_sound(job.total)<0)return -1;
    REQUIRE(indexed.local || indexed.next_audio==indexed.audio_count,"Some audio was not written");
    uint32_t frames=(uint32_t)job.total,keys=0;
    Presentation window={0};
    for(uint32_t i=0;i<frames;i++){
        int64_t dts=(int64_t)i-job.delay;
        int64_t pts=dts+indexed.cts[i]/indexed.step;
        REQUIRE(accept_picture(&window,pts,dts,frames,indexed.keys[i]),"Invalid final picture order");
        keys+=indexed.keys[i];
    }
    REQUIRE(closed_window(&window,frames),"Final display timeline is incomplete");
    // A single, contiguous video sample per chunk makes all positions explicit.
    // Preserve the source sample description and its original time scale.
    Box root=indexed.root,stbl=indexed.path[4];
    uint32_t length=8+indexed.format.n+indexed.times.n+(16+4*keys)+(16+8*frames)+28+
                    (20+4*frames)+(16+8*frames);
    uint32_t size=root.n-stbl.n+length;
    uint64_t extent=indexed.append-indexed.mdat;
    REQUIRE((indexed.wide || extent<=UINT32_MAX) && indexed.append<=INT64_MAX-size,
            "Output too large for original MP4 layout");
    uint8_t *data=av_malloc(size);
    REQUIRE(data,"Cannot allocate the revised movie index");
    size_t prefix=(size_t)(stbl.data-root.data);
    memcpy(data,root.data,prefix);
    uint8_t *p=data+prefix;
    AV_WB32(p,length);
    memcpy(p+4,"stbl",4);
    p+=8;
    memcpy(p,indexed.format.data,indexed.format.n);p+=indexed.format.n;
    memcpy(p,indexed.times.data,indexed.times.n);p+=indexed.times.n;
    p=indexed_box(p,"stss",16+4*keys,keys);
    for(uint32_t k=0;k<frames;k++)if(indexed.keys[k]){
        AV_WB32(p,k+1);p+=4;
    }
    p=indexed_box(p,"ctts",16+8*frames,frames);
    for(uint32_t k=0;k<frames;k++){
        AV_WB32(p,1);AV_WB32(p+4,indexed.cts[k]);p+=8;
    }
    p=indexed_box(p,"stsc",28,1);
    AV_WB32(p,1);AV_WB32(p+4,1);AV_WB32(p+8,1);p+=12;
    p=indexed_box(p,"stsz",20+4*frames,0);
    AV_WB32(p,frames);p+=4;
    for(uint32_t k=0;k<frames;k++){
        AV_WB32(p,indexed.video[k].size);p+=4;
    }
    p=indexed_box(p,"co64",16+8*frames,frames);
    for(uint32_t k=0;k<frames;k++){
        AV_WB64(p,indexed.video[k].offset);p+=8;
    }
    int ok=p==data+prefix+length;
    if(ok)memcpy(p,stbl.data+stbl.n,root.n-prefix-stbl.n);
    for(int j=0;j<4;j++){
        Box old=indexed.path[j];
        AV_WB32(data+(old.data-root.data),old.n-stbl.n+length);
    }
    uint8_t total[8];AV_WB64(total,extent);
    ok=ok && write_at(data,size,indexed.append) &&
        write_at(total+(indexed.wide?0:4),indexed.wide?8:4,indexed.mdat+(indexed.wide?8:0)) &&
        !ftruncate(job.fd,(off_t)(indexed.append+size));
    for(uint32_t pos=0;ok && pos<size;){
        uint32_t part=FFMIN(262144u,size-pos);
        ok=read_at(job.fd,indexed.scratch,part,indexed.append+pos) &&
            !memcmp(data+pos,indexed.scratch,part);
        pos+=part;
    }
    av_free(data);
    REQUIRE(ok,"Cannot finalize or read back the new MP4 index");
    return 0;
}
