/* Optional random-access revision on clone-capable local storage.
 * Accept only one self-contained MP4 media extent with one sample per
 * video chunk. Verify the whole index before changing a private clone.
 * Unchanged sample offsets stay valid. Superseded bytes are overwritten.
 * A different layout uses the ordinary remux before any edit has started.
 */
#include <sys/clonefile.h>
#include <sys/xattr.h>

typedef struct { uint8_t *data; uint32_t n; } Box;
static struct {
    int active, width, big, directory_created;
    char *source, *directory;
    struct stat identity;
    uint64_t mdat, begin, end, append;
    Box parent[5], offsets, sizes, sync;
    uint8_t *keys;
    int64_t last, count;
    uint64_t cleared, changed;
} local;

static int same_master(const struct stat *a,const struct stat *b) {
    return a->st_size==b->st_size && a->st_ino==b->st_ino && a->st_dev==b->st_dev &&
        a->st_mtimespec.tv_sec==b->st_mtimespec.tv_sec && a->st_mtimespec.tv_nsec==b->st_mtimespec.tv_nsec &&
        a->st_ctimespec.tv_sec==b->st_ctimespec.tv_sec && a->st_ctimespec.tv_nsec==b->st_ctimespec.tv_nsec;
}
static void finish_local(void) {
    if(local.directory_created)rmdir(local.directory);
    free(local.source);free(local.directory);
    av_free(local.parent[0].data);av_free(local.keys);
    memset(&local,0,sizeof local);
}
static int read_at(int fd,void *dest,size_t n,uint64_t offset) {
    uint8_t *p=dest;
    while(n && !cancelled){
        ssize_t r=pread(fd,p,n,(off_t)offset);
        if(r<0 && errno==EINTR)continue;
        if(r<=0)return 0;
        n-=(size_t)r; p+=r; offset+=(uint64_t)r;
    }
    return n==0;
}
static int write_at(const void *data,size_t n,uint64_t offset) {
    const uint8_t *p=data;
    while(n && !cancelled){
        ssize_t r=pwrite(job.fd,p,n,(off_t)offset);
        if(r<0 && errno==EINTR)continue;
        if(r<=0)return 0;
        n-=(size_t)r; p+=r; offset+=(uint64_t)r;
    }
    return n==0;
}
static Box child_box(Box parent,const char *kind,int ordinal) {
    Box none={0},result={0};
    for(uint32_t pos=8;pos<parent.n;){
        if(parent.n-pos<8)return none;
        uint32_t n=AV_RB32(parent.data+pos);
        if(n<8 || n>parent.n-pos)return none;
        if(!memcmp(parent.data+pos+4,kind,4)){
            if(ordinal==0)result=(Box){parent.data+pos,n};
            else if(ordinal<0 && memcmp(kind,"trak",4))return none;
            ordinal--;
        }
        pos+=n;
    }
    return result;
}
static uint64_t local_offset(int64_t frame) {
    const uint8_t *p=local.offsets.data+16+frame*local.width;
    return local.width==8?AV_RB64(p):AV_RB32(p);
}
static uint32_t local_size(int64_t frame) {
    return AV_RB32(local.sizes.data+20+4*frame);
}
#define ACCEPT(x) do{if(!(x)){ if(getenv("BLOOD_TRACE_LAYOUT"))fprintf(stderr,"Local revision fallback, check %d.\n",__LINE__);return 0;}}while(0)

// Compare the container tables to the demuxer's interpretation. Require all
// track payloads to account for every byte exactly once before zeroing any.
static int scan_samples(void) {
    int nv=avformat_index_get_entries_count(job.video);
    int na=job.audio?avformat_index_get_entries_count(job.audio):0;
    ACCEPT(nv==job.total && nv<=500000 && na>=0 && na<=2000000);
    ACCEPT(!job.audio || (na>0 && na==job.audio->nb_frames));
    uint64_t pos=local.begin;
    int vi=0,ai=0;
    while(vi<nv || ai<na) {
        const AVIndexEntry *v=vi<nv?avformat_index_get_entry(job.video,vi):NULL;
        const AVIndexEntry *a=ai<na?avformat_index_get_entry(job.audio,ai):NULL;
        ACCEPT(!cancelled && (vi==nv || v) && (ai==na || a));
        const AVIndexEntry *e=v && (!a || v->pos<a->pos)?v:a;
        ACCEPT(e && e->pos>=0 && (uint64_t)e->pos==pos && e->size>0 && (uint64_t)e->size<=local.end-pos);
        if(e==v){
            ACCEPT(local_offset(vi)==pos && local_size(vi)==(uint32_t)v->size &&
                   !!(v->flags&AVINDEX_KEYFRAME)==local.keys[vi] &&
                   av_compare_ts(v->timestamp,job.video->time_base,vi,job.period)==0);
            vi++;
        }else ai++;
        pos+=(uint64_t)e->size;
    }
    ACCEPT(pos==local.end);
    return 1;
}

static int scan_local(int fd) {
    const uint64_t length=(uint64_t)local.identity.st_size;
    ACCEPT(job.total>0 && job.total<=500000 && job.video->index==0);
    if(job.audio)ACCEPT(job.audio->index==1);
    for(uint64_t pos=0;pos<length;){
        uint8_t head[16];
        ACCEPT(length-pos>=8 && read_at(fd,head,8,pos));
        uint64_t n=AV_RB32(head);
        int big=n==1;
        if(big){
            ACCEPT(length-pos>=16 && read_at(fd,head+8,8,pos+8));
            n=AV_RB64(head+8);
        }
        ACCEPT(n>=(big?16u:8u) && n<=length-pos);
        if(!memcmp(head+4,"mdat",4)){
            ACCEPT(!local.begin && pos>0);
            local.mdat=pos;
            local.big=big;
            local.begin=pos+(big?16:8);
            local.end=local.append=pos+n;
        }else if(!memcmp(head+4,"moov",4)){
            ACCEPT(!big && local.begin && local.end==pos && pos+n==length && n<=32*1024*1024);
            local.parent[0]=(Box){av_malloc((size_t)n),(uint32_t)n};
            ACCEPT(local.parent[0].data && read_at(fd,local.parent[0].data,(size_t)n,pos));
        }else ACCEPT(!local.begin && (!memcmp(head+4,"ftyp",4) || (!memcmp(head+4,"free",4) && n==8)));
        pos+=n;
    }
    Box root=local.parent[0];
    ACCEPT(root.data && !child_box(root,"mvex",0).n && !child_box(root,"trak",job.audio?2:1).n);
    if(job.audio)ACCEPT(child_box(root,"trak",1).n);
    const char *names[]={"trak","mdia","minf","stbl"};
    for(int i=0;i<4;i++){
        local.parent[i+1]=child_box(local.parent[i],names[i],0);
        ACCEPT(local.parent[i+1].n);
    }
    Box hdlr=child_box(local.parent[2],"hdlr",0);
    ACCEPT(hdlr.n>=20 && !memcmp(hdlr.data+16,"vide",4));
    Box edit=child_box(child_box(local.parent[1],"edts",0),"elst",0);
    ACCEPT(edit.n==28 && !AV_RB32(edit.data+8) && AV_RB32(edit.data+12)==1 &&
           !AV_RB32(edit.data+20) && AV_RB32(edit.data+24)==65536);
    Box table=local.parent[4];
    uint32_t frames=(uint32_t)job.total;
    Box fmt=child_box(table,"stsd",0),times=child_box(table,"stts",0),chunks=child_box(table,"stsc",0);
    Box sizes=child_box(table,"stsz",0),keys=child_box(table,"stss",0);
    Box offsets=child_box(table,"stco",0);
    local.width=offsets.n?4:8;
    if(!offsets.n)offsets=child_box(table,"co64",0);
    ACCEPT(fmt.n>=24 && AV_RB32(fmt.data+12)==1 && !memcmp(fmt.data+20,"avc1",4));
    ACCEPT(times.n==24 && AV_RB32(times.data+12)==1 && AV_RB32(times.data+16)==frames &&
           av_compare_ts(AV_RB32(times.data+20),job.video->time_base,1,job.period)==0);
    ACCEPT(chunks.n==28 && AV_RB32(chunks.data+12)==1 && AV_RB32(chunks.data+16)==1 &&
           AV_RB32(chunks.data+20)==1 && AV_RB32(chunks.data+24)==1);
    ACCEPT(sizes.n==20+frames*4 && !AV_RB32(sizes.data+12) && AV_RB32(sizes.data+16)==frames);
    ACCEPT(offsets.n==16+frames*local.width && AV_RB32(offsets.data+12)==frames);
    ACCEPT(keys.n>=20 && AV_RB32(keys.data+12)<=frames && keys.n==16+4*AV_RB32(keys.data+12));
    // In particular, no ctts, sdtp, encryption or sample-group data can
    // silently retain dependencies that moved with the original pictures.
    ACCEPT(table.n==8+fmt.n+times.n+chunks.n+sizes.n+keys.n+offsets.n);
    local.offsets=offsets;local.sizes=sizes;local.sync=keys;
    local.keys=av_calloc(frames,1);
    ACCEPT(local.keys);
    uint32_t prev=0;
    for(uint32_t i=0;i<AV_RB32(keys.data+12);i++){
        uint32_t id=AV_RB32(keys.data+16+4*i);
        ACCEPT(id>prev && id<=frames);
        local.keys[id-1]=1;
        prev=id;
    }
    ACCEPT(local.keys[0] && scan_samples());
    return 1;
}
#undef ACCEPT

static int local_setup(const char *input,const char *output,const struct stat *known) {
    struct stat st;
    int fd=open(input,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    char *name=NULL;
    int clone=-1,created=0,ok=0;
    if(fd<0)return 0;
    if(fstat(fd,&st) || !S_ISREG(st.st_mode) || !same_master(&st,known))goto done;
    local.identity=st;
    local.last=-1;
    if(!scan_local(fd))goto done;
    local.source=strdup(input);
    if(!local.source || asprintf(&local.directory,"%s.revision.XXXXXX",output)<0 ||
       !mkdtemp(local.directory))goto done;
    local.directory_created=1;
    if(asprintf(&name,"%s/working.mp4",local.directory)<0)goto done;
    if(cancelled || clonefile(input,name,CLONE_NOFOLLOW))goto done;
    created=1;
    clone=open(name,O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if(clone<0 || fstat(clone,&st) || !S_ISREG(st.st_mode) || st.st_ino==known->st_ino ||
       st.st_size!=known->st_size || st.st_dev!=known->st_dev || fchmod(clone,0600))goto done;
    if(fremovexattr(clone,"local.bloodencoder.edit-map-v1",0) && errno!=ENOATTR)goto done;
    if(lstat(input,&st) || !same_master(&st,known))goto done;
    job.staged=1;
    job.fd=clone;
    job.temp=name;
    job.need_idr=1;
    local.active=1;
    ok=1;
done:
    close(fd);
    if(!ok){
        if(clone>=0)close(clone);
        if(created)unlink(name);
        free(name);
        finish_local();
    }
    return ok;
}

static int local_replace(AVPacket *p) {
    int64_t index=p->pts;
    REQUIRE(index>=0 && index<job.total && index>local.last && p->pts==p->dts &&
            p->duration==1 && p->size>0 && p->size<=(32<<20),"Invalid replacement packet order");
    uint64_t pos=local_offset(index);
    uint32_t size=local_size(index);
    REQUIRE(pos>=local.begin && pos<local.end && size<=local.end-pos,"Invalid original sample range");
    uint32_t incoming=(uint32_t)p->size;
    // Keep smaller pictures in their old slots. Larger pictures move into
    // new space at the end of mdat. No replaced payload survives in a gap.
    uint64_t dest=pos;
    uint32_t occupied=incoming;
    if(incoming>size){
        dest=local.append;
        local.append+=incoming;
        occupied=0;
        REQUIRE((local.width==8 || local.append<=UINT32_MAX) &&
                (local.big || local.append-local.mdat<=UINT32_MAX),
                "The file has outgrown its local index. Turn off local playback");
    }
    REQUIRE(write_at(p->data,incoming,dest),"Failed to write replacement picture");
    static const uint8_t blank[65536]={0};
    uint32_t remaining=size-occupied;
    local.cleared+=remaining;
    local.changed+=incoming;
    while(remaining){
        size_t part=FFMIN(remaining,sizeof blank);
        REQUIRE(write_at(blank,part,pos+size-remaining),"Cannot clear the previous picture");
        remaining-=(uint32_t)part;
    }
    uint8_t *entry=local.offsets.data+16+index*local.width;
    if(local.width==8)AV_WB64(entry,dest);else AV_WB32(entry,(uint32_t)dest);
    AV_WB32(local.sizes.data+20+index*4,incoming);
    local.keys[index]=!!(p->flags&AV_PKT_FLAG_KEY);
    local.last=index;
    local.count++;
    av_packet_unref(p);
    return 0;
}

static int local_commit(void) {
    struct stat st;
    REQUIRE(local.count==job.replaced+job.padding && local.keys[0],"Incomplete local edit");
    // A patch can introduce a new IDR between original sync samples. Rewrite
    // the sync list, adjusting exactly its five ancestor box lengths.
    uint32_t keys=0;
    for(int64_t i=0;i<job.total;i++)keys+=local.keys[i];
    uint32_t new_sync=16+4*keys;
    int64_t delta=(int64_t)new_sync-local.sync.n;
    uint32_t length=(uint32_t)(local.parent[0].n+delta);
    uint8_t *index=av_malloc(length);
    REQUIRE(index,"Cannot allocate the revised sample index");
    const uint8_t *original=local.parent[0].data;
    size_t prefix=(size_t)(local.sync.data-original);
    memcpy(index,original,prefix);
    memcpy(index+prefix,local.sync.data,16);
    AV_WB32(index+prefix,new_sync);
    AV_WB32(index+prefix+12,keys);
    uint32_t j=0;
    for(int64_t i=0;i<job.total;i++)if(local.keys[i]){
        AV_WB32(index+prefix+16+4*j,(uint32_t)(i+1));
        j++;
    }
    size_t suffix=local.parent[0].n-prefix-local.sync.n;
    memcpy(index+prefix+new_sync,local.sync.data+local.sync.n,suffix);
    for(unsigned i=0;i<5;i++){
        Box ancestor=local.parent[i];
        AV_WB32(index+(ancestor.data-original),(uint32_t)(ancestor.n+delta));
    }
    uint8_t sizebytes[8];
    uint64_t bytes=local.append-local.mdat;
    AV_WB64(sizebytes,bytes);
    int ok=write_at(index,length,local.append) &&
           write_at(sizebytes+(local.big?0:4),local.big?8:4,local.mdat+(local.big?8:0)) &&
           !ftruncate(job.fd,(off_t)(local.append+length));
    // Read back the complete new index, in bounded chunks.
    for(uint32_t at=0;ok && at<length;){
        uint32_t part=FFMIN(length-at,local.parent[0].n);
        ok=read_at(job.fd,local.parent[0].data,part,local.append+at) &&
           !memcmp(local.parent[0].data,index+at,part);
        at+=part;
    }
    av_free(index);
    REQUIRE(ok,"Cannot finalize the APFS movie index");
    REQUIRE(!lstat(local.source,&st) && same_master(&st,&local.identity),"Master changed during export");
    fprintf(stderr,"Local APFS revision. %"PRId64" pictures replaced, %"PRIu64" payload bytes written, %"PRIu64
                   " superseded bytes cleared, %u index bytes.\n",local.count,local.changed,local.cleared,length);
    return 0;
}
