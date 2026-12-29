// Check that CPU output conforms to the common Main sample description.
// Rebuilding or shifting the slice payload is unnecessary.
static int direct_slices(const AVPacket *pkt,unsigned index){
    if(pkt->size<6)return 0;
    const uint8_t *src=pkt->data;
    int n=pkt->size,count=0;
    unsigned last=0;
    while(n>=6){
        unsigned sz=AV_RB32(src);
        if(sz<2 || sz>(unsigned)n-4)return 0;
        uint8_t unit=src[4];
        unsigned idr=(unit&31)==5;
        if((unit&128) || !(unit&96) || idr!=(index==0) || (!idr && (unit&31)!=1))return 0;
        if(++count>64)return 0;
        Header h={0};
        header_open(&h,src+5,sz-1);
        unsigned mb=get_ue(&h);
        if((count==1 && mb) || (count>1 && mb<=last) || get_ue(&h)!=(idr?7:5) ||
                get_ue(&h) || bits_get(&h,5)!=(index&31))return 0;
        last=mb;
        if(idr)get_ue(&h);
        if(bits_get(&h,6)!=((index*2)&63) || bits_get(&h,idr?2:3))return 0;
        if(get_ue(&h)>102 || get_ue(&h)!=1 || !h.ok)return 0;
        src+=4+sz;n-=4+sz;
    }
    return n==0 && count>0;
}
