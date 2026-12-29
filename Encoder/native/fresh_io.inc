/* Per-file read policy for independent cold-start measurements on macOS.
 * Never purge the machine's cache or change the host's preferences.
 * F_NOCACHE is a request on this descriptor, not a reboot guarantee. */
#include <fcntl.h>
typedef struct { int fd; int64_t size; int header; } UncachedInput;

static int uncached_read(void *opaque,uint8_t *buffer,int n){
    UncachedInput *file=opaque;
    // The initial read is usually just ftyp, a media header, and a
    // seek to the sample table. Leave the large buffer for playback.
    if(file->header)n=FFMIN(n,32768);
    for(;;){
        if(interrupted)return AVERROR_EXIT;
        ssize_t got=read(file->fd,buffer,(size_t)n);
        if(got>0)return (int)got;
        if(!got)return AVERROR_EOF;
        if(errno!=EINTR)return AVERROR(errno);
    }
}
static int64_t uncached_seek(void *opaque,int64_t offset,int mode){
    UncachedInput *file=opaque;
    if(interrupted)return AVERROR_EXIT;
    if(mode&AVSEEK_SIZE)return file->size;
    mode&=~AVSEEK_FORCE;
    if(mode!=SEEK_SET && mode!=SEEK_CUR && mode!=SEEK_END)return AVERROR(EINVAL);
    off_t result=lseek(file->fd,(off_t)offset,mode);
    return result<0?AVERROR(errno):(int64_t)result;
}
static void release_uncached(AVIOContext *io){
    if(!io)return;
    UncachedInput *file=io->opaque;
    if(file){close(file->fd);free(file);}
    av_freep(&io->buffer);
    avio_context_free(&io);
}
static void close_source(AVFormatContext **ctx){
    AVIOContext *io=*ctx && ((*ctx)->flags&AVFMT_FLAG_CUSTOM_IO)?(*ctx)->pb:NULL;
    avformat_close_input(ctx);
    release_uncached(io);
}
static int open_source(const char *path,const AVInputFormat *mov,AVDictionary **opts){
    const char *request=getenv("BLOOD_UNCACHED_IO");
    if(!request || strcmp(request,"1"))return avformat_open_input(&in,path,mov,opts);
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    if(fd<0)return AVERROR(errno);
    struct stat fresh;
    if(fstat(fd,&fresh) || !S_ISREG(fresh.st_mode) || fresh.st_dev!=opened_stat.st_dev ||
       fresh.st_ino!=opened_stat.st_ino || fresh.st_size!=opened_stat.st_size){
        close(fd);return AVERROR(EINVAL);
    }
    if(fcntl(fd,F_NOCACHE,1)<0){
        int err=errno;close(fd);return AVERROR(err);
    }
    UncachedInput *file=malloc(sizeof *file);
    uint8_t *buf=av_malloc(1024*1024);
    AVIOContext *io=file && buf?avio_alloc_context(buf,1024*1024,0,file,uncached_read,NULL,uncached_seek):NULL;
    if(!io){close(fd);free(file);av_free(buf);return AVERROR(ENOMEM);}
    *file=(UncachedInput){fd,fresh.st_size,1};
    in=avformat_alloc_context();
    if(!in){release_uncached(io);return AVERROR(ENOMEM);}
    in->pb=io;
    in->flags|=AVFMT_FLAG_CUSTOM_IO;
    int rc=avformat_open_input(&in,path,mov,opts);
    file->header=0;
    if(rc<0)release_uncached(io);
    else fprintf(stderr,"Reading input with F_NOCACHE.\n");
    return rc;
}
