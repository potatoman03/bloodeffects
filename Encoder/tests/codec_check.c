// Encode NV12 from stdin or checksum decoded NV12 from stdin. Test only.
// The CRC of the encoder's own reconstructed picture must match the
// independent decoder for every displayed luma and chroma plane.
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef NDEBUG
#error This verification program requires assertions.
#endif
#include <assert.h>
#include <zlib.h>
#include <x264.h>
typedef struct { uint8_t *p; int bytes; } Storage;
static uint8_t *reserve(void *opaque,int capacity){
    Storage *s=opaque;
    assert(s && !s->p && capacity>0 && capacity<=(32<<20));
    s->bytes=capacity;
    s->p=malloc((size_t)capacity+64);
    assert(s->p);
    memset(s->p+capacity,0x5a,64);
    return s->p;
}
static void check(int k,int w,int h,x264_image_t *image){
    assert(image->i_plane==2 && image->i_csp==X264_CSP_NV12);
    printf("%d",k);
    for(int i=0;i<2;i++){
        uint32_t c=crc32(0L,Z_NULL,0);
        for(int y=0;y<(h>>i);y++)
            c=crc32(c,image->plane[i]+y*image->i_stride[i],w);
        printf(" %08x",c);
    }
    puts("");
}
// Deliberately straightforward scalar reference. Read each row from
// stdin again for the independent oracle and the direct NV12 submission.
static void materialize(x264_image_t *img,int w,int h,int action){
    uint8_t *row=malloc(w);assert(row);
    for(int uv=0;uv<2;uv++){
        uint8_t *base=img->plane[uv];
        int lines=h>>uv;
        if(action==1 && uv)memset(base,128,(size_t)w*lines);
        if(action==4 || action==5)
            for(int i=0;i<lines/2;i++){
                uint8_t *a=base+i*w,*b=base+(lines-i-1)*w;
                memcpy(row,a,w);memcpy(a,b,w);memcpy(b,row,w);
            }
        if(action==2 || action==5)
            for(int i=0;i<lines;i++){
                uint8_t *a=base+i*w;
                memcpy(row,a,w);
                for(int j=0;j<w;j++)
                    a[j]=row[uv ? w-2-(j&~1)+(j&1) : w-1-j];
            }
    }
    free(row);
}
int main(int argc,char **argv) {
    assert(argc==4||argc==7);
    int w=atoi(argv[1]),h=atoi(argv[2]),n=atoi(argv[3]),enc=(argc==7);
    assert(w>0 && h>0 && !(w%2) && !(h%2) && n>0);
    FILE *out=NULL;
    x264_t *c=NULL;
    x264_param_t p;
    if(enc){
        int rate=atoi(argv[4])*1000;
        assert(x264_param_default_preset(&p,"ultrafast","zerolatency")==0);
        p.i_width=w;p.i_height=h;p.i_csp=X264_CSP_NV12;
        p.i_fps_num=30;p.i_fps_den=1;p.i_timebase_num=1;p.i_timebase_den=30;
        p.b_vfr_input=0;p.b_sliced_threads=1;p.i_threads=atoi(argv[5]);
        p.i_keyint_max=rate>30000?30:60;p.b_repeat_headers=1;p.b_annexb=0;p.b_full_recon=1;
        p.rc.i_rc_method=X264_RC_ABR;p.rc.i_bitrate=rate;p.rc.i_vbv_max_bitrate=rate*3/2;p.rc.i_vbv_buffer_size=rate;
        p.rc.f_vbv_buffer_init=.9;
        p.vui.i_colorprim=1;p.vui.i_transfer=1;p.vui.i_colmatrix=1;p.vui.b_fullrange=0;
        p.b_blood_delivery=1;
        p.pf_blood_reserve=reserve;
        p.i_blood_error_floor=rate>=30000?220:0;
        p.i_blood_hint_limit=rate>=30000?720:0;
        p.i_log_level=X264_LOG_INFO;
        assert(x264_param_apply_profile(&p,"main")==0);
        c=x264_encoder_open(&p);assert(c);
        out=fopen(argv[6],"wbx");assert(out);
    }
    x264_picture_t in,recon;
    x264_picture_init(&recon);
    assert(!x264_picture_alloc(&in,X264_CSP_NV12,w,h));
    for(int k=0;k<n;k++){
        for(int i=0;i<2;i++){
            assert(in.img.i_stride[i]==w);
            size_t size=(size_t)w*(h>>i);
            if(fread(in.img.plane[i],1,size,stdin)!=size){fprintf(stderr,"short read at %d\n",k);return 1;}
        }
        if(!enc){check(k,w,h,&in.img);continue;}
        Storage storage={0};
        const char *transform=getenv("CHECK_NV12_VIEW");
        if(transform){
            const int sequence[]={2,0,1,5,4,2,5,0,4,1};
            int action=sequence[(k/13)%10];
            if(!strcmp(transform,"oracle"))materialize(&in.img,w,h,action);
            else {assert(!strcmp(transform,"direct"));in.i_blood_transform=action;}
        }
        in.i_pts=k;
        in.opaque=&storage;
        in.i_type=k%60==0?X264_TYPE_IDR:X264_TYPE_AUTO;
        x264_nal_t *pkt=NULL;int count=0;
        int len=x264_encoder_encode(c,&pkt,&count,&in,&recon);
        assert(len>0 && count>0 && recon.i_pts==k);
        check(k,w,h,&recon.img);
        assert(recon.opaque==&storage && storage.p && pkt[0].p_payload==storage.p && len<=storage.bytes);
        for(int j=0;j<64;j++)assert(storage.p[storage.bytes+j]==0x5a);
        // Validate, then change each 4-byte AVCC length into a start code for
        // the independent decoder. The payload bytes stay untouched.
        int pos=0;
        for(int j=0;j<count;j++){
            uint8_t *bytes=pkt[j].p_payload;
            int size=pkt[j].i_payload;
            assert(size>4 && size<=len-pos && bytes==storage.p+pos);
            uint32_t length=((uint32_t)bytes[0]<<24)|((uint32_t)bytes[1]<<16)|((uint32_t)bytes[2]<<8)|bytes[3];
            assert(length==(uint32_t)size-4);
            bytes[0]=bytes[1]=bytes[2]=0;bytes[3]=1;
            pos+=size;
        }
        assert(pos==len);
        assert(fwrite(storage.p,1,len,out)==(size_t)len);
        free(storage.p);
    }
    if(enc){
        assert(!x264_encoder_delayed_frames(c));
        x264_encoder_close(c);
        x264_param_cleanup(&p);
        assert(!fclose(out));
    }
    x264_picture_clean(&in);
    return 0;
}
