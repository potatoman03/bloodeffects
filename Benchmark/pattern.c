// Synthetic, temporally unique 30 fps UHD test footage. Writes raw NV12.
// Four independently moving textured quadrants, hard cuts, ramps, frame ID.
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
enum {W=3840,H=2160, TX=4096, TY=2048};
static uint8_t tex[TY][TX], uv[TY/2][TX], frame[H*3/2][W];
static float noise(int x,int y,int s){
    uint32_t a=(uint32_t)x*0x9e3779b1u+(uint32_t)y*0x31415927u+s;
    a=(a^(a>>16))*0x45d9f3b; a=(a^(a>>16))*0x45d9f3b;
    return (int)(a>>16) / 32768.f-1;
}
static float field(int x,int y,int s){
    float v=0;
    for(int h=256;h>=1;h/=2){
        int i=x/h,j=y/h; float f=(x%h)/(float)h, g=(y%h)/(float)h;
        float a=noise(i,j,s+h)*(1-f)+noise(i+1,j,s+h)*f;
        float b=noise(i,j+1,s+h)*(1-f)+noise(i+1,j+1,s+h)*f;
        v+=((1-g)*a+g*b)*sqrtf(h)*2.7f;
    }
    return v;
}
static int clip(int y){return y<16?16:y>235?235:y;}
int main(int argc,char **argv){
    int n=argc>1?atoi(argv[1]):18000;
    for(int y=0;y<TY;y++)for(int x=0;x<TX;x++){
        float v=field(x,y,153);
        tex[y][x]=clip(119+v+13*sin(.11*v+.021*y)+((x%256<3 || y%256<3)?39:0));
        if(!((x|y)&1)){
            uv[y/2][x]=128+32*sin(x*.007+y*.004);
            uv[y/2][x+1]=128+35*cos(y*.012-x*.004);
        }
    }
    for(int t=0;t<n;t++){
        for(int j=0;j<4;j++){
            int s=t/210+j, x=2*(int)(540+498*sin(.0017*t*(1+s%5)+s*2.1));
            int y=2*(int)(232+220*cos(.0036*t*(1+s%3)+s*1.4));
            for(int k=0;k<H/2;k++)
                memcpy(frame[j/2*(H/2)+k]+j%2*(W/2),tex[y+k]+x,W/2);
            for(int k=0;k<H/4;k++)
                memcpy(frame[H+j/2*(H/4)+k]+j%2*(W/2),uv[y/2+k]+x,W/2);
        }
        for(int y=0;y<96;y++){
            for(int i=0;i<16;i++) memset(frame[y]+i*96,(t>>i&1)?230:20,96);
            for(int i=0;i<24;i++) memset(frame[y]+1536+i*96,16+i*9,96);
        }
        int block=(t*13)%(W-160);
        for(int y=H-128;y<H;y++)memset(frame[y]+block,228,160);
        if(fwrite(frame,1,sizeof frame,stdout)!=sizeof frame)return 2;
    }
    return 0;
}
