// Optional local layout for an exact permutation of one source or a mapped delivery.
// The file is a separate APFS clone. Every original media sample must occur
// exactly once. Never retain trimmed, muted or superseded media in this mode.
#include <sys/clonefile.h>
#include <libavutil/intreadwrite.h>

typedef struct { uint8_t *b; uint32_t bytes; } Atom;
typedef struct {
    uint64_t media_start, media_stop;
    uint8_t *base, *next;
    const int64_t *spans;
    size_t length;
    int fd;
    uint32_t duration;
} FileIndex;

// Only parse small, 32-bit child boxes from a known, self-contained MP4.
// Unknown extended sizes, fragments, foreign layouts etc. take the regular path.
static Atom find_atom(Atom a,const char *type,int skip){
    for(uint32_t pos=8; pos<=a.bytes && a.bytes-pos>=8;){
        uint32_t n=AV_RB32(a.b+pos);
        if(n<8 || n>a.bytes-pos)break;
        if(!memcmp(a.b+pos+4,type,4) && !skip--)return (Atom){a.b+pos,n};
        pos+=n;
    }
    return (Atom){NULL,0};
}
#include "layout_checks.inc"
static uint8_t *relocated_buffer(const FileIndex *fi,uint8_t *b) {
    return fi->next+(b-fi->base);
}
static int validate_idr(int fd, uint64_t pos, uint32_t size) {
    if(!size || size>(32U<<20))return 0;
    AVPacket *pkt=av_packet_alloc();
    int ok=pkt && av_new_packet(pkt,(int)size)==0;
    if(ok){
        pkt->flags=AV_PKT_FLAG_KEY;
        ok=pread(fd,pkt->data,size,(off_t)pos)==size && is_idr(pkt);
    }
    av_packet_free(&pkt);
    return ok;
}
#define LOCAL_TEST(rule) do{if(!(rule)){if(getenv("BLOOD_TRACE_LAYOUT"))fprintf(stderr,"Sequential fallback, check %d.\n",__LINE__);goto fallback;}}while(0)
static int reorder_samples(const FileIndex *fi,Atom track,int is_audio){
    int ok=0;
    uint32_t *start=NULL,*perm=NULL;
    uint8_t *key=NULL;
    Atom mdia=find_atom(track,"mdia",0),hdlr=find_atom(mdia,"hdlr",0);
    LOCAL_TEST(hdlr.bytes>=20 && !memcmp(hdlr.b+16,is_audio?"soun":"vide",4));
    Atom tables=find_atom(find_atom(mdia,"minf",0),"stbl",0);
    Atom times=find_atom(tables,"stts",0), sizes=find_atom(tables,"stsz",0);
    Atom layout=find_atom(tables,"stsc",0), sync=find_atom(tables,"stss",0);
    Atom offsets=find_atom(tables,"co64",0);
    int wide=offsets.b!=NULL;
    if(!wide)offsets=find_atom(tables,"stco",0);
    int stride=wide?8:4;
    LOCAL_TEST(times.bytes==24 && AV_RB32(times.b+12)==1 && sizes.bytes>=20 &&
        AV_RB32(sizes.b+12)==0 && offsets.bytes>=16 && layout.bytes>=28);
    LOCAL_TEST(!find_atom(tables,"ctts",0).b && !find_atom(tables,"sdtp",0).b &&
         !find_atom(tables,"saiz",0).b && !find_atom(tables,"senc",0).b);
    uint32_t count=AV_RB32(sizes.b+16),groups=AV_RB32(layout.b+12),chunks=AV_RB32(offsets.b+12);
    LOCAL_TEST(count && count<=2000000 && count==AV_RB32(times.b+16) &&
               sizes.bytes==20+4*count && groups && groups<=chunks && chunks<=count &&
               layout.bytes==16+12*groups && offsets.bytes==16+stride*chunks && AV_RB32(layout.b+16)==1);
    Atom edit=find_atom(find_atom(track,"edts",0),"elst",0);
    LOCAL_TEST(edit.bytes==28 && AV_RB32(edit.b+8)==0 && AV_RB32(edit.b+12)==1 &&
               AV_RB32(edit.b+24)==65536);
    int64_t lead=AV_RB32(edit.b+20);
    LOCAL_TEST(AV_RB32(edit.b+16)==fi->duration &&
        track_header(fi,track,is_audio,count,AV_RB32(times.b+20),(uint32_t)lead,wide));
    uint32_t prime=0;
    if(is_audio){
        LOCAL_TEST(audio && audio->codecpar->codec_id==AV_CODEC_ID_AAC &&
            audio_unit.den==48000 && !sync.b && AV_RB32(times.b+20)==1024 &&
            (lead==1024 || lead==3072) && count==audio->nb_frames);
        prime=(uint32_t)lead/1024;
    }else{
        LOCAL_TEST(!lead && count==video->nb_frames && sync.bytes>=20 &&
                video->codecpar->codec_id==AV_CODEC_ID_H264);
        uint32_t keys=AV_RB32(sync.b+12);
        LOCAL_TEST(keys>0 && keys<=count && sync.bytes==16+4*keys);
        key=calloc(count,1);
        LOCAL_TEST(key);
        for(uint32_t i=0;i<keys;i++){
            uint32_t sample=AV_RB32(sync.b+16+4*i);
            LOCAL_TEST(sample && sample<=count && !key[sample-1] && (!i || sample>AV_RB32(sync.b+12+4*i)));
            key[sample-1]=1;
        }
    }
    LOCAL_TEST(count>prime);
    start=calloc((size_t)count+1,sizeof(uint32_t));
    perm=calloc(count,sizeof(uint32_t));
    LOCAL_TEST(start && perm);
    // The inverse chunk map includes a sentinel for a sample that is NOT
    // a chunk boundary. We keep stsc intact only when chunk sizes line up.
    uint32_t cursor=0,group=0;
    for(uint32_t chunk=0;chunk<chunks;chunk++){
        if(group+1<groups && AV_RB32(layout.b+16+12*(group+1))==chunk+1)group++;
        const uint8_t *run=layout.b+16+12*group;
        uint32_t length=AV_RB32(run+4);
        LOCAL_TEST(length && length<=count-cursor && AV_RB32(run+8)==1);
        start[cursor]=chunk+1;
        cursor+=length;
    }
    LOCAL_TEST(group+1==groups && cursor==count);
    start[count]=chunks+1;
    cursor=prime;
    for(uint32_t j=0;j<prime;j++)perm[j]=j;
    for(size_t i=0;i<fi->length;i+=2){
        int64_t a=fi->spans[i],b=fi->spans[i+1];
        LOCAL_TEST(a>=0 && a<b && b<=video->nb_frames);
        if(is_audio){
            int64_t x=av_rescale_q(a,period,audio_unit),y=av_rescale_q(b,period,audio_unit);
            LOCAL_TEST(x%1024==0 && y%1024==0 &&
                       av_compare_ts(x,audio_unit,a,period)==0 && av_compare_ts(y,audio_unit,b,period)==0);
            a=prime+x/1024;b=prime+y/1024;
        }
        LOCAL_TEST(a>=prime && b<=count && b-a<=count-cursor && start[a] && start[b]);
        if(!is_audio) LOCAL_TEST(key[a]);
        for(int64_t j=a;j<b;j++)perm[cursor++]=(uint32_t)j;
    }
    LOCAL_TEST(cursor==count);
    uint32_t next_key=0;
    for(uint32_t i=0;i<count;){
        uint32_t source=perm[i],c=start[i],s=start[source];
        LOCAL_TEST(c && s && c<=chunks && s<=chunks);
        uint8_t *old=offsets.b+16+(s-1)*stride;
        uint64_t offset=wide?AV_RB64(old):AV_RB32(old);
        LOCAL_TEST(offset>=fi->media_start && offset<fi->media_stop);
        memcpy(relocated_buffer(fi,offsets.b+16+(c-1)*stride),old,stride);
        do {
            LOCAL_TEST(source<count && perm[i]==source);
            uint8_t *p=sizes.b+20+4*source;
            uint32_t size=AV_RB32(p);
            LOCAL_TEST(size && size<=fi->media_stop-offset);
            memcpy(relocated_buffer(fi,sizes.b+20+4*i),p,4);
            if(!is_audio && key[source]){
                LOCAL_TEST(next_key<AV_RB32(sync.b+12));
                AV_WB32(relocated_buffer(fi,sync.b+16+4*next_key),i+1);
                next_key++;
                // Only the first sample at each join must be a closed IDR.
                if(!i || perm[i-1]+1!=source) LOCAL_TEST(validate_idr(fi->fd,offset,size));
            }
            offset+=size;
            i++;source++;
        }while(i<count && !start[i]);
        LOCAL_TEST(source<=count && start[source]==s+1);
    }
    LOCAL_TEST(is_audio || next_key==AV_RB32(sync.b+12));
    ok=1;
fallback:
    free(start);free(perm);free(key);return ok;
}

// Return 1 after atomic publication, 0 for a safe sequential remux, -1 on
// cancellation, a stale source or a real error. No existing file is replaced.
int32_t be_index(const char *dst, size_t len, const int64_t *spans,size_t n) {
    // Direct mode uses the input itself, with no claim of a match to
    // another file. A mapped recut has already verified both full hashes.
    if(!reference_file && !asset_file && in && in->url){
        reference_file=strdup(in->url);
        reference_stat=opened_stat;
    }
    REQUIRE(reference_file && n>=2 && n<=20000 && n%2==0 &&
            len && !memchr(dst,0,len),"Cannot index this file.");
    REQUIRE(path_still_matches(asset_file,&asset_stat) && path_still_matches(reference_file,&reference_stat),
            "The source or reference changed before the export started.");
    int rc=0;
    char *published=strndup(dst,len),*directory=NULL,*temp=NULL;
    int created=0,owned=0,output_fd=-1;
    FileIndex fi={.fd=-1,.spans=spans,.length=n};
    uint64_t length=(uint64_t)reference_stat.st_size;
    uint32_t bytes=0;
    struct stat statbuf;
    if(!published || lstat(published,&statbuf)==0 || errno!=ENOENT) {
        free(published);fprintf(stderr,"Choose a new writable output file.\n");return -1;
    }
    LOCAL_TEST(video && video->nb_frames>0 && video->nb_frames<=2000000 && !video->codecpar->video_delay);
    // Defensive proof of full coverage. Every interval must be disjoint.
    int64_t total=0;
    for(size_t i=0;i<n;i+=2){
        LOCAL_TEST(spans[i]>=0 && spans[i]<spans[i+1] && spans[i+1]<=video->nb_frames);
        total+=spans[i+1]-spans[i];
        for(size_t j=0;j<i;j+=2) LOCAL_TEST(spans[i]>=spans[j+1] || spans[j]>=spans[i+1]);
    }
    LOCAL_TEST(total==video->nb_frames);
    fi.fd=open(reference_file,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    LOCAL_TEST(fi.fd>=0 && fstat(fi.fd,&statbuf)==0 && unchanged(&statbuf,&reference_stat));
    LOCAL_TEST(only_movie_attributes(fi.fd));
    for(uint64_t pos=0;pos<length;){
        uint8_t header[16];
        LOCAL_TEST(length-pos>=8 && pread(fi.fd,header,8,(off_t)pos)==8);
        uint64_t size=AV_RB32(header),prefix=8;
        if(size==1){
            LOCAL_TEST(length-pos>=16 && pread(fi.fd,header+8,8,(off_t)pos+8)==8);
            size=AV_RB64(header+8);
            prefix=16;
        }
        LOCAL_TEST(size>=prefix && size<=length-pos);
        if(!memcmp(header+4,"mdat",4)){
            LOCAL_TEST(!fi.media_start);
            fi.media_start=pos+prefix;fi.media_stop=pos+size;
        }else if(!memcmp(header+4,"moov",4)){
            LOCAL_TEST(prefix==8 && pos+size==length && fi.media_stop==pos && size<=(32U<<20));
            bytes=(uint32_t)size;
        }else if(!pos){
            LOCAL_TEST(!memcmp(header+4,"ftyp",4) && prefix==8 && size>=16 && size<=64);
            uint8_t brand[4];
            LOCAL_TEST(pread(fi.fd,brand,4,8)==4 && !memcmp(brand,"isom",4));
        }else LOCAL_TEST(!memcmp(header+4,"free",4) && size==8);
        LOCAL_TEST(pos || !memcmp(header+4,"ftyp",4));
        pos+=size;
    }
    LOCAL_TEST(fi.media_start && bytes>8);
    fi.base=malloc(bytes);fi.next=malloc(bytes);
    LOCAL_TEST(fi.base && fi.next && pread(fi.fd,fi.base,bytes,(off_t)fi.media_stop)==bytes);
    memcpy(fi.next,fi.base,bytes);
    Atom moov={fi.base,bytes};
    LOCAL_TEST(basic_header(moov,&fi));
    LOCAL_TEST(reorder_samples(&fi,find_atom(moov,"trak",0),0));
    if(audio)LOCAL_TEST(reorder_samples(&fi,find_atom(moov,"trak",1),1));
    LOCAL_TEST(all_bytes_used(&fi,moov));
    LOCAL_TEST(!interrupted && asprintf(&directory,"%s.index.XXXXXX",published)>0 && mkdtemp(directory));
    created=1;
    LOCAL_TEST(asprintf(&temp,"%s/movie.mp4",directory)>0);
    LOCAL_TEST(fclonefileat(fi.fd,AT_FDCWD,temp,CLONE_NOOWNERCOPY)==0);
    owned=1;
    output_fd=open(temp,O_RDWR|O_CLOEXEC|O_NOFOLLOW);
    LOCAL_TEST(output_fd>=0 && fstat(output_fd,&statbuf)==0 && statbuf.st_size==reference_stat.st_size &&
               statbuf.st_ino!=reference_stat.st_ino && fchmod(output_fd,0600)==0);
    // The original edit map describes the old movie and cannot follow this copy.
    LOCAL_TEST(only_movie_attributes(output_fd));
    LOCAL_TEST(fremovexattr(output_fd,MAP_NAME,0)==0 || errno==ENOATTR);
    LOCAL_TEST(pwrite(output_fd,fi.next,bytes,(off_t)fi.media_stop)==bytes);
    LOCAL_TEST(pread(output_fd,fi.base,bytes,(off_t)fi.media_stop)==bytes && !memcmp(fi.base,fi.next,bytes));
    int status=close(output_fd);
    output_fd=-1;
    LOCAL_TEST(status==0);
    if(interrupted || !path_still_matches(asset_file,&asset_stat) || !path_still_matches(reference_file,&reference_stat)){
        fprintf(stderr,"Cancelled or source changed before publication.\n");rc=-1;goto fallback;
    }
    if(renamex_np(temp,published,RENAME_EXCL)<0) {
        rc=problem("Cannot publish local movie",AVERROR(errno));goto fallback;
    }
    owned=0;
    fprintf(stderr,"Local APFS index. Updated %u bytes of movie metadata.\n",bytes);
    fprintf(stderr,"Copied %"PRId64" video frames, encoded 0.\n",total);
    if(getenv("BLOOD_PROGRESS"))fprintf(stderr,"render %"PRId64" %"PRId64"\n",total,total);
    if(getenv("BLOOD_PROGRESS"))fprintf(stderr,"frames %"PRId64" 0 0 clone\n",total);
    rc=1;
fallback:
    if(output_fd>=0)close(output_fd);
    if(fi.fd>=0)close(fi.fd);
    if(owned)unlink(temp);
    if(created)rmdir(directory);
    free(fi.base);free(fi.next);
    free(published);free(temp);free(directory);
    if(!rc && (interrupted || !path_still_matches(asset_file,&asset_stat) ||
       !path_still_matches(reference_file,&reference_stat))){
        fprintf(stderr,"Cancelled or input changed during local export.\n");return -1;
    }
    return rc;
}
#undef LOCAL_TEST
