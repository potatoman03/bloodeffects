// The host is the only writer to three fixed NV12 surfaces. The inherited
// memory object is already unlinked. stdout is a private, full-duplex Unix
// socket. One index grants a surface. Its AVC packet releases that surface.
// No project or target name is available to this worker.
#include <sys/mman.h>
#include <sys/socket.h>
enum { HOST_SLOTS=3 };
static struct {
    void *base;
    size_t length;
    CVPixelBufferRef image[HOST_SLOTS];
} host_frames;
static void host_close(void){
    for(int k=0;k<HOST_SLOTS;k++)if(host_frames.image[k])CVPixelBufferRelease(host_frames.image[k]);
    if(host_frames.base && host_frames.base!=MAP_FAILED)munmap(host_frames.base,host_frames.length);
    host_frames=(typeof(host_frames)){0};
}
int32_t be_open_render(const int64_t *v,size_t n){
    REQUIRE(!in && !out && v && n==8 && v[0]>=16 && v[0]<=8192 && v[1]>=16 && v[1]<=8192 &&
            !(v[0]&1) && !(v[1]&1) && v[0]*v[1]<=35389440 && v[3]>=1 && v[3]<=10000000 &&
            v[2]>=v[3] && v[2]<=120*v[3] && v[4]>0 && v[4]<=100000000 &&
            v[5]>0 && v[5]<=250 && v[6]>0 && v[6]<=16 && (v[7]==0 || v[7]==1),
            "Invalid render plan.");
    struct sockaddr addr;
    socklen_t sz=sizeof addr;
    struct stat st;
    size_t w=v[0],h=v[1],pitch=(w+63)&~(size_t)63;
    size_t bytes=pitch*h*3/2;
    host_frames.length=bytes*HOST_SLOTS;
    REQUIRE(!getpeername(STDOUT_FILENO,&addr,&sz) && addr.sa_family==AF_UNIX &&
            !fstat(STDIN_FILENO,&st) && st.st_size>=(int64_t)host_frames.length &&
            st.st_size<(int64_t)host_frames.length+getpagesize(),"The render command requires a Premiere session.");
    signal(SIGPIPE,SIG_IGN);
    signal(SIGTERM,stop_work);
    signal(SIGINT,stop_work);
    host_frames.base=mmap(NULL,host_frames.length,PROT_READ,MAP_SHARED,STDIN_FILENO,0);
    REQUIRE(host_frames.base!=MAP_FAILED,"Cannot open the Premiere frame surfaces.");
    for(int i=0;i<HOST_SLOTS;i++){
        uint8_t *at=(uint8_t *)host_frames.base+i*bytes;
        void *planes[2]={at,at+pitch*h};
        size_t widths[2]={w,w/2},heights[2]={h,h/2},strides[2]={pitch,pitch};
        CVReturn status=CVPixelBufferCreateWithPlanarBytes(NULL,w,h,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                NULL,0,2,planes,widths,heights,strides,NULL,NULL,NULL,&host_frames.image[i]);
        REQUIRE(status==kCVReturnSuccess && host_frames.image[i],"Cannot describe the Premiere render surface.");
    }
    CHECK(avformat_alloc_output_context2(&out,NULL,"mp4",NULL));
    vout=avformat_new_stream(out,NULL);
    REQUIRE(vout,"Cannot allocate the render stream.");
    bridge_active=1;
    period=(AVRational){(int)v[3],(int)v[2]};
    planned=v[4];
    policy.slices=v[6];policy.seconds=2;policy.detail=v[7];
    fresh.width=w;fresh.height=h;fresh.aspect=(AVRational){1,1};
    fresh.mbps=v[5];fresh.vlc=1;fresh.lanes=1;
    Worker *lane=fresh.lane;
    lane->packet=av_packet_alloc();
    REQUIRE(lane->packet,"Cannot allocate a rendered video packet.");
    CHECK(fresh_codec(lane));
    CHECK(fresh_header());
    return 0;
}
int32_t be_rendered(int64_t index){
    REQUIRE(index==frames_written && index>=0 && index<planned && host_frames.base &&
            fresh.started && !interrupted,"Missing or out-of-order Premiere frame.");
    uint8_t token[4];
    size_t have=0;
    while(have<sizeof token){
        ssize_t r=read(STDOUT_FILENO,token+have,sizeof token-have);
        if(r<0 && errno==EINTR && !interrupted)continue;
        REQUIRE(!interrupted && r>0,"Premiere stopped rendering.");
        have+=r;
    }
    REQUIRE(AV_RB32(token)==(uint32_t)index,"Invalid Premiere frame index.");
    Worker *lane=fresh.lane;
    AVFrame f={0};
    f.width=fresh.width;f.height=fresh.height;
    f.pts=index;f.duration=1;f.time_base=period;
    f.pict_type=index?AV_PICTURE_TYPE_NONE:AV_PICTURE_TYPE_I;
    f.data[3]=(uint8_t *)host_frames.image[index%HOST_SLOTS];
    CHECK(avc_send(&lane->avc,&f,lane->packet,0));
    CHECK(avc_receive(&lane->avc));
    CHECK(bridge_packet(lane->packet,index));
    av_packet_unref(lane->packet);
    frames_written++;
    return 0;
}
int32_t be_end_render(int64_t n){
    REQUIRE(!interrupted && host_frames.base && n==planned && frames_written==n,
            "The Premiere render is incomplete.");
    return bridge_packet(NULL,n);
}
