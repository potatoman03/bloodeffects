/* Local test-fixture helper for macOS. Never purges system or application caches.
 * The optional destination is created exclusively. Sequential reads and writes
 * with F_NOCACHE deliberately give this test distinct data blocks on APFS.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <stddef.h>
#include <fcntl.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <inttypes.h>
#include <string.h>

#define SLOT(name,index) _Static_assert(offsetof(struct rusage_info_v4,name)==(index)*8, "Unexpected Darwin rusage layout")
SLOT(ri_resident_size,8);
SLOT(ri_phys_footprint,9);
SLOT(ri_proc_start_abstime,10);
SLOT(ri_diskio_bytesread,18);
SLOT(ri_diskio_byteswritten,19);
SLOT(ri_logical_writes,29);
SLOT(ri_lifetime_max_phys_footprint,30);

static void error(const char *what) {
    perror(what);
    exit(1);
}
static void check(int result,const char *where){
    if(result<0)error(where);
}
static struct stat regular(int fd) {
    struct stat s;
    check(fstat(fd,&s),"fstat");
    if(!S_ISREG(s.st_mode) || s.st_size<1 || s.st_size>=(int64_t)64*1024*1024*1024){
        fprintf(stderr,"Use the generated local fixture.\n"); exit(2);
    }
    return s;
}
static void inspect(int fd){
    struct stat s=regular(fd);
    size_t bytes=(size_t)s.st_size, unit=(size_t)getpagesize(), pages=(bytes+unit-1)/unit;
    char *flags=calloc(pages,1);
    if(!flags)error("page flags");
    void *map=mmap(NULL,bytes,PROT_READ,MAP_PRIVATE,fd,0);
    if(map==MAP_FAILED)error("read-only mapping");
    check(mincore(map,bytes,flags),"mincore");
    size_t count=0;
    for(size_t i=0;i<pages;i++)count+=!!(flags[i]&MINCORE_INCORE);
    check(munmap(map,bytes),"unmap");
    free(flags);
    printf("{\"bytes\":%zu,\"page_size\":%zu,\"pages\":%zu,\"resident_pages\":%zu}\n",bytes,unit,pages,count);
}
static void write_copy(int src,const char *path){
    struct stat before=regular(src);
    check(fcntl(src,F_NOCACHE,1),"uncached input");
    int dst=open(path,O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    check(dst,"create new fixture");
    check(fcntl(dst,F_NOCACHE,1),"uncached output");
    size_t size=1024*1024;
    void *block=NULL;
    int err=posix_memalign(&block,(size_t)getpagesize(),size);
    if(err){errno=err;error("aligned block");}
    for(;;){
        ssize_t n=read(src,block,size);
        if(n<0 && errno==EINTR)continue;
        if(n<0)error("input read");
        if(!n)break;
        for(ssize_t at=0;at<n;){
            ssize_t wrote=write(dst,(uint8_t *)block+at,(size_t)(n-at));
            if(wrote<0 && errno==EINTR)continue;
            if(wrote<=0)error("destination write");
            at+=wrote;
        }
    }
    free(block);
    check(fsync(dst),"sync new fixture");
    struct stat made=regular(dst),after=regular(src);
    if(made.st_size!=before.st_size || made.st_size!=after.st_size ||
       (made.st_dev==after.st_dev && made.st_ino==after.st_ino) ||
       before.st_mtimespec.tv_sec!=after.st_mtimespec.tv_sec ||
       before.st_mtimespec.tv_nsec!=after.st_mtimespec.tv_nsec){
        fprintf(stderr,"Input changed while preparing a new fixture.\n");exit(1);
    }
    check(close(dst),"close new fixture");
}
int main(int argc,char **argv){
    if(argc!=2 && argc!=3){
        fputs("Use Storage FILE to inspect resident pages or Storage SOURCE NEW_FILE for a fresh copy.\n",stderr);
        return 2;
    }
    int in=open(argv[1],O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    check(in,"open source");
    if(argc==3)write_copy(in,argv[2]);
    else inspect(in);
    check(close(in),"close source");
    return 0;
}
