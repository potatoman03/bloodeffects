/* Verify every coefficient mask with independently computed scalar scans. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int16_t dctcoef;
typedef struct { int32_t last,mask; _Alignas(16) dctcoef level[18]; } x264_run_level_t;
#include "blood_levels.h"
static void trial(unsigned len,unsigned shape,unsigned pattern){
    static const int16_t stress[] = {1,-32768,32767,-1,2,-2,255,-255,256,-256,1024,-1024,27,-28,157,-73};
    dctcoef d[16];
    for(unsigned i=0;i<len;i++)
        d[i]=(shape&(1u<<i))?stress[(i+pattern)&15]:0;
    x264_run_level_t out;
    memset(&out,0xa5,sizeof(out));
    int n=len==15?blood_level15(d,&out):blood_level16(d,&out);
    int last=-1,k=0;
    for(int i=len-1;i>=0;i--)if(d[i]){
        if(!k)last=i;
        assert(k<n && out.level[k]==d[i]);k++;
    }
    assert(out.last==last && out.mask==(int32_t)shape && n==k);
    assert((unsigned short)out.level[16]==0xa5a5 && (unsigned short)out.level[17]==0xa5a5);
}
int main(void){
    for(unsigned len=15;len<=16;len++)
        for(unsigned r=0;r<(1u<<len);r++)
            for(unsigned s=0;s<16;s++)trial(len,r,s);
    puts("All 1,572,864 coefficient scans agreed with scalar order, count, last and mask.");
}
