// Large compressed packets can arrive on several worker queues and go
// back on the one publisher. Give their last user control of the storage.
#include <sys/mman.h>
static void fresh_drop_mapping(void *ctx,uint8_t *data){
    size_t bytes=(uintptr_t)ctx;
    munmap(data,bytes);
}
static int fresh_new_packet(AVPacket *pkt,int size){
    REQUIRE(size>0 && size<=32<<20 && !pkt->size && !pkt->buf, "Invalid packet reservation.");
    if(size<65536)return av_new_packet(pkt,size);
    // Anonymous pages begin at zero, including FFmpeg's input padding.
    // Unmapping is driven by the last AVBuffer reference, even if the muxer
    // retains compressed packets for AAC/video interleaving.
    size_t bytes=(size_t)size+AV_INPUT_BUFFER_PADDING_SIZE;
    void *region=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    if(region==MAP_FAILED)return av_new_packet(pkt,size);
    AVBufferRef *ref=av_buffer_create(region,bytes,fresh_drop_mapping,(void *)(uintptr_t)bytes,0);
    if(!ref){munmap(region,bytes);return AVERROR(ENOMEM);}
    pkt->buf=ref;pkt->data=ref->data;pkt->size=size;
    return 0;
}
