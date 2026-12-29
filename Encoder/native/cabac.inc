// Join freshly encoded Main-profile AVC from two local encoder sessions.
// Only accept a known closed, progressive, one-reference I/P configuration.
// The entropy-coded slice data remains byte aligned and unchanged.
typedef struct { unsigned pos,end,ok; uint8_t data[128]; } Header;
static unsigned bits_get(Header *h,unsigned n){
    if(n>31 || h->pos+n>h->end){h->ok=0;return 0;}
    unsigned x=0;
    while(n--){x=x*2+((h->data[h->pos/8]>>(7-h->pos%8))&1);h->pos++;}
    return x;
}
static void bits_put(Header *h,unsigned value,unsigned n){
    if(n>31 || h->pos+n>sizeof h->data*8){h->ok=0;return;}
    while(n--){h->data[h->pos/8]|=((value>>n)&1)<<(7-h->pos%8);h->pos++;}
}
static unsigned get_ue(Header *h){
    unsigned n=0;
    while(h->ok && !bits_get(h,1))if(++n>24){h->ok=0;return 0;}
    return (1u<<n)-1+bits_get(h,n);
}
static void put_ue(Header *h,unsigned value){
    if(value>0x1ffffff){h->ok=0;return;}
    unsigned n=31-__builtin_clz(value+1);
    bits_put(h,0,n);bits_put(h,value+1,n+1);
}
static unsigned header_open(Header *h,const uint8_t *s,unsigned length){
    unsigned j=0,zero=0;
    h->ok=1;
    for(unsigned i=0;i<length && j<sizeof h->data;i++){
        if(zero==2 && s[i]==3){zero=0;continue;}
        h->data[j++]=s[i];
        zero=s[i]?0:zero+1;
    }
    h->end=j*8;
    return j;
}
static unsigned ebsp(uint8_t *dest,const uint8_t *data,unsigned length){
    unsigned zero=0,j=0;
    for(unsigned i=0;i<length;i++){
        if(zero==2 && data[i]<=3){dest[j++]=3;zero=0;}
        dest[j++]=data[i];zero=data[i]?0:zero+1;
    }
    return j;
}
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
// CAVLC has no byte-alignment step before entropy data. Move the unchanged
// bit string after the new header, rewriting only the emulation-prevention
// bytes and the trailing alignment after rbsp_stop_one_bit.
typedef struct { uint8_t *ptr; unsigned zeros; } Escaper;
static inline void esc_byte(Escaper *e,unsigned v){
    if(e->zeros==2 && v<=3){*e->ptr++=3;e->zeros=0;}
    *e->ptr++=(uint8_t)v;
    e->zeros=v?0:e->zeros+1;
}
static int shift_cavlc(uint8_t *dst,const uint8_t *src,unsigned n,Header *r,Header *w){
    if(!r->ok || !w->ok || w->pos!=r->pos+7 || w->pos>512 || !n || !src[n-1])return -1;
    // A seven-bit displacement is a one-bit right-to-left carry.
    // Start on the first full entropy byte. Write the prefix bitwise.
    while(r->pos%8){
        unsigned bit=bits_get(r,1);
        if(!r->ok)return -1;
        bits_put(w,bit,1);
    }
    if(!w->ok || w->pos%8!=7)return -1;
    unsigned old=r->pos/8,len=w->pos/8;
    Escaper out={.ptr=dst};
    for(unsigned i=0;i<len;i++)esc_byte(&out,w->data[i]);
    unsigned carry=w->data[len];
    unsigned zero=0,index=0;
    for(unsigned i=0;i<n;i++){
#if defined(__aarch64__)
        // Fast path for an entropy run without an escape boundary. Both
        // shifted and unshifted bytes must rule out consecutive zeroes.
        if(index>=old && n-i>=16 && !zero && !out.zeros){
            uint8x16_t v=vld1q_u8(src+i);
            uint8x16_t a=vshlq_n_u8(v,1);
            uint8x16_t b=vorrq_u8(vextq_u8(vdupq_n_u8((uint8_t)carry),a,15),vshrq_n_u8(v,7));
            uint8x16_t nonzero=vminq_u8(v,b);
            if(vminvq_u8(nonzero)){
                vst1q_u8(out.ptr,b);out.ptr+=16;
                carry=vgetq_lane_u8(a,15);
                index+=16;i+=15;
                continue;
            }
        }
#endif
        unsigned byte=src[i];
        if(zero==2 && byte==3){
            if(i+1>=n || src[i+1]>3)return -1;
            zero=0;continue;
        }
        zero=byte?0:zero+1;
        if(index++<old)continue;
        esc_byte(&out,carry|(byte>>7));
        carry=(byte&127)<<1;
    }
    if(index<old)return -1;
    if(carry)esc_byte(&out,carry);
    return (int)(out.ptr-dst);
}
static int change_header(uint8_t *dst,const uint8_t *src,unsigned n,unsigned index,unsigned source_id,int vlc){
    if(n<3 || !(src[0]&0x60) || (src[0]&0x80))return -1;
    int idr=(src[0]&31)==5;
    if(idr!=(index==0) || (!idr && (src[0]&31)!=1))return -1;
    Header r={0},w={.ok=1};
    header_open(&r,src+1,n-1);
    unsigned mb=get_ue(&r),type=get_ue(&r),pps=get_ue(&r),num=bits_get(&r,4);
    if(type!=(idr?7:5) || pps!=source_id || num!=(index&15))return -1;
    put_ue(&w,mb);put_ue(&w,type);put_ue(&w,0);
    bits_put(&w,index&31,5);
    if(idr)put_ue(&w,get_ue(&r));
    bits_put(&w,index&63,6);
    if(idr){
        if(bits_get(&r,2))return -1;
        bits_put(&w,0,2);
    }else{
        // No reference override, list modifications or memory-management op.
        if(bits_get(&r,3))return -1;
        bits_put(&w,0,3);
        if(!vlc){
            unsigned init=get_ue(&r);if(init>2)return -1;
            put_ue(&w,init);
        }
    }
    unsigned qp=get_ue(&r),filter=get_ue(&r);
    if(qp>102 || filter>2)return -1;
    put_ue(&w,qp);put_ue(&w,filter);
    if(filter!=1){put_ue(&w,get_ue(&r));put_ue(&w,get_ue(&r));}
    if(vlc){
        *dst=*src;
        int size=shift_cavlc(dst+1,src+1,n-1,&r,&w);
        return size>0?size+1:-1;
    }
    while(r.pos%8)if(!bits_get(&r,1))return -1;
    while(w.ok && w.pos%8)bits_put(&w,1,1);
    if(!r.ok || !w.ok || !r.pos || !w.pos || r.pos>512 || w.pos>512 ||
       !r.data[r.pos/8-1] || !w.data[w.pos/8-1])return -1;
    uint8_t old[128];
    unsigned skip=ebsp(old,r.data,r.pos/8);
    if(skip+1>=n || memcmp(old,src+1,skip))return -1;
    *dst=*src;
    unsigned wrote=ebsp(dst+1,w.data,w.pos/8);
    memcpy(dst+1+wrote,src+1+skip,n-1-skip);
    return (int)(n-skip+wrote);
}
static int translate(AVPacket *p,unsigned index,unsigned id,int vlc){
    if(!p || p->size<5 || p->size>32*1024*1024)return -1;
    uint8_t *tmp=av_malloc((size_t)p->size*(vlc?2:1)+128*64);
    if(!tmp)return -1;
    const uint8_t *src=p->data;
    unsigned remain=(unsigned)p->size,pos=0,count=0;
    int result=-1;
    while(remain>=5){
        unsigned n=AV_RB32(src);src+=4;remain-=4;
        if(!n || n>remain)goto done;
        unsigned type=src[0]&31;
        if(type==5 || type==1){
            if(++count>64)goto done;
            int used=change_header(tmp+pos+4,src,n,index,id,vlc);
            if(used<1)goto done;
            AV_WB32(tmp+pos,used);
            pos+=4+used;
        }else if(type==12){
            AV_WB32(tmp+pos,n);
            memcpy(tmp+pos+4,src,n);pos+=4+n;
        }else if(type!=6 && type!=9)goto done;
        src+=n;remain-=n;
    }
    if(remain || !count || !pos)goto done;
    if(av_packet_make_writable(p)<0)goto done;
    if(pos>(unsigned)p->size){
        if(av_grow_packet(p,(int)pos-p->size)<0)goto done;
    }else av_shrink_packet(p,(int)pos);
    memcpy(p->data,tmp,pos);
    result=0;
done:
    av_free(tmp);
    return result;
}
