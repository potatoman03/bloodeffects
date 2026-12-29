// Accept fixed HEVC sample descriptions with independent IDR groups.
// There is one base layer, 4-byte NAL lengths and 8-bit 4:2:0 only.
// The caller owns codecpar for the duration of this input. All sample
// inspection runs on the reader thread before a packet is dispatched.
typedef struct {
    const uint8_t *nal[3];
    size_t size[3];
} HEVCParameters;
static int fresh_hevc_description(const uint8_t *data,size_t n,HEVCParameters *out){
    if(!data || n<23 || data[0]!=1 || (data[16]&3)!=1 || (data[17]&7) ||
       (data[18]&7) || (data[21]&3)!=3)return 0;
    *out=(HEVCParameters){0};
    int arrays=data[22];
    const uint8_t *p=data+23;
    n-=23;
    for(int a=0;a<arrays;a++){
        if(n<3)return 0;
        int kind=p[0]&63, count=AV_RB16(p+1);
        p+=3;n-=3;
        if((kind<32 || kind>34) && kind!=39 && kind!=40)return 0;
        for(int j=0;j<count;j++){
            if(n<2)return 0;
            size_t size=AV_RB16(p);
            n-=2;p+=2;
            if(size<3 || size>n || p[0]!=(kind<<1) || (p[1]&248) || !(p[1]&7))return 0;
            if(kind>=32 && kind<=34){
                int k=kind-32;
                if(out->nal[k])return 0;
                out->nal[k]=p;out->size[k]=size;
            }
            n-=size;p+=size;
        }
    }
    return !n && out->nal[0] && out->nal[1] && out->nal[2];
}
static int fresh_hevc_sample(const uint8_t *p,size_t n,int key,const HEVCParameters *init){
    int slices=0,first_kind=-1;
    while(n>=7){
        size_t bytes=AV_RB32(p);
        n-=4;p+=4;
        if(bytes<3 || bytes>n || (p[0]&129) || (p[1]&248) || !(p[1]&7))return 0;
        int k=p[0]>>1;
        if(k<=5 || k==19 || k==20){
            // Only TRAIL/TSA/STSA within an IDR group. CRA, RASL and RADL
            // are not independent starts for a reordered work queue.
            if((k==19 || k==20)!=!!key || !!(p[2]&128)!=!slices)return 0;
            if(first_kind>=0 && first_kind!=k)return 0;
            first_kind=k;
            slices++;
        }else if(k>=32 && k<=34){
            if(bytes!=init->size[k-32] || memcmp(p,init->nal[k-32],bytes))return 0;
        }else if(k<35 || k>40)return 0;
        p+=bytes;
        n-=bytes;
    }
    return !n && slices>0;
}
