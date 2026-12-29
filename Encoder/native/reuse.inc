// Store a local edit map only when requested. It travels with the exact MP4 as
// an APFS extended attribute. There are no filenames or external cache lookups.
// The two SHA-256 hashes detect stale inputs, not maliciously forged metadata.
#include <CommonCrypto/CommonDigest.h>
#include <sys/xattr.h>
#include <fcntl.h>
#define MAP_NAME "local.bloodencoder.edit-map-v1"
enum { MAP_SPANS=2048, MAP_HEADER=4 };
typedef struct {
    uint8_t source_hash[CC_SHA256_DIGEST_LENGTH];
    uint8_t movie_hash[CC_SHA256_DIGEST_LENGTH];
    uint8_t map_hash[CC_SHA256_DIGEST_LENGTH];
    int64_t values[MAP_HEADER+2*MAP_SPANS];
} MapData;
static MapData delivery;
static int register_master;
static size_t map_bytes;
static char *asset_file, *reference_file;
static struct stat asset_stat,reference_stat;

static int unchanged(const struct stat *s,const struct stat *t){
    return s->st_dev==t->st_dev && s->st_ino==t->st_ino && s->st_size==t->st_size &&
        s->st_mtimespec.tv_sec==t->st_mtimespec.tv_sec &&
        s->st_mtimespec.tv_nsec==t->st_mtimespec.tv_nsec &&
        s->st_ctimespec.tv_sec==t->st_ctimespec.tv_sec &&
        s->st_ctimespec.tv_nsec==t->st_ctimespec.tv_nsec;
}
static int path_still_matches(const char *path,const struct stat *known){
    struct stat st;
    return !path || (!stat(path,&st) && unchanged(&st,known));
}
static int movie_hash(const char *path,uint8_t *hash,struct stat *st){
    struct stat start,end;
    int fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);
    if(fd<0)return -1;
    uint8_t *block=malloc(1024*1024);
    int ok=block && fstat(fd,&start)==0 && S_ISREG(start.st_mode) && start.st_size>0;
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    off_t total=0;
    while(ok && !interrupted){
        ssize_t n=read(fd,block,1024*1024);
        if(n<0 && errno==EINTR)continue;
        if(n<=0){if(n<0)ok=0;break;}
        CC_SHA256_Update(&ctx,block,(CC_LONG)n);
        total+=n;
    }
    free(block);
    ok=ok && !interrupted && !fstat(fd,&end) && total==start.st_size && unchanged(&start,&end);
    close(fd);
    if(!ok)return -1;
    if(st)*st=end;
    CC_SHA256_Final(hash,&ctx);
    return 0;
}
static int map_readable(const int64_t *data,size_t n) {
    if(n<6 || n>MAP_HEADER+2*MAP_SPANS || data[0]<1 || data[0]>100000000 ||
        (data[1]!=3 && data[1]!=4) || data[2]<1 || data[2]>500 ||
        data[3]<1 || data[3]>MAP_SPANS || 4+data[3]*2!=(int64_t)n)return 0;
    int64_t sum=0;
    for(size_t i=MAP_HEADER;i<n;i+=2){
        if(data[i]<0 || data[i]>=data[i+1] || data[i+1]>data[0])return 0;
        sum+=data[i+1]-data[i];
    }
    return sum>0 && sum<=100000000;
}
int32_t be_remember(const char *orig,size_t len,const int64_t *values,size_t n) {
    REQUIRE(!asset_file && len && !memchr(orig,0,len) && map_readable(values,n),
            "Invalid reference map. Use up to 2,048 unmodified source ranges.");
    asset_file=strndup(orig,len);
    fprintf(stderr,"Checking original media…\n");
    REQUIRE(asset_file && !movie_hash(asset_file,delivery.source_hash,&asset_stat),
            "Cannot fingerprint the original movie. Check that it is no longer changing.");
    map_bytes=n*sizeof(int64_t);
    memcpy(delivery.values,values,map_bytes);
    CC_SHA256(values,(CC_LONG)map_bytes,delivery.map_hash);
    register_master=1;
    return 0;
}
static int map_commit(void) {
    if(register_master){
        fprintf(stderr,"Checking the export and saving its edit map…\n");

        REQUIRE(!movie_hash(scratch,delivery.movie_hash,NULL),
                "Cannot verify the new master.");
        REQUIRE(setxattr(scratch,MAP_NAME,&delivery,offsetof(MapData,values)+map_bytes,0,XATTR_CREATE)==0,
                "Cannot store the edit map. Save this master on an APFS volume.");
    }
    REQUIRE(path_still_matches(asset_file,&asset_stat) && path_still_matches(reference_file,&reference_stat),
            "The original or the previous export changed during the job.");
    return 0;
}
int32_t be_lookup(const char *orig,size_t n,const char *previous,size_t m,int64_t *payload,size_t capacity) {
    signal(SIGINT,stop_work);
    signal(SIGTERM,stop_work);
    REQUIRE(!asset_file && n && m && !memchr(orig,0,n) && !memchr(previous,0,m),"Invalid reference paths.");
    asset_file=strndup(orig,n);
    reference_file=strndup(previous,m);
    REQUIRE(asset_file && reference_file,"Cannot store paths.");
    ssize_t size=getxattr(reference_file,MAP_NAME,&delivery,sizeof delivery,0,0);
    REQUIRE(size>(ssize_t)offsetof(MapData,values),
            "Select a local H.264 export made with Save edit map enabled. Its map may have been stripped.");
    size_t bytes=(size_t)size - offsetof(MapData,values);
    size_t count=bytes/sizeof(int64_t);
    uint8_t hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(delivery.values,(CC_LONG)bytes,hash);
    REQUIRE(count<=capacity && bytes%sizeof(int64_t)==0 && map_readable(delivery.values,count) &&
            !memcmp(hash,delivery.map_hash,sizeof hash),"The edit map is damaged.");
    fprintf(stderr,"Checking the original movie and previous delivery…\n");
    REQUIRE(!movie_hash(asset_file,hash,&asset_stat) && !memcmp(hash,delivery.source_hash,sizeof hash),
            "The source no longer matches the original movie. Make a new full export.");
    REQUIRE(!movie_hash(reference_file,hash,&reference_stat) && !memcmp(hash,delivery.movie_hash,sizeof hash),
            "The previous delivery has changed. Make a new full export.");
    memcpy(payload,delivery.values,bytes);
    return (int32_t)count;
}
