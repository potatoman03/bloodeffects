// Decode the two AAC tracks independently. All primary statistics compare
// unshifted samples. An optional lag estimate is a second diagnostic only.
enum { BC_BLOCK=32768, BC_LAG=4096 };
typedef struct {
    double left[2],right[2],product[2];
    double delta[2];
    int64_t n,changed;
    float peak;
} Energy;
typedef struct {
    Energy raw,aligned;
    int offset,estimated,exact,paired;
    const char *status;
} Audio;
static Audio sound;
static float wave[2][2][BC_BLOCK];
static int audio_read(Input *p,int n,float dst[2][BC_BLOCK]){
    int written=0;
    while(written<n && !stopping){
        if(p->position>=p->frame->nb_samples){
            int rc=next_frame(p);
            if(rc<0)return -1;
            NEED(rc,"Audio ended early at sample %"PRId64".",p->decoded);
            AVFrame *a=p->frame;
            NEED(a->format==AV_SAMPLE_FMT_FLTP && a->sample_rate==p->rate &&
                 a->ch_layout.nb_channels==p->channels && a->nb_samples>0,"AAC format changed.");
            NEED(a->pts!=AV_NOPTS_VALUE &&
                 !av_compare_ts(a->pts,p->track->time_base,p->audio_start+p->decoded,(AVRational){1,p->rate}),
                 "Audio timestamps contain a gap or overlap at sample %"PRId64".",p->decoded);
            p->position=0;
        }
        int take=FFMIN(n-written,p->frame->nb_samples-p->position);
        for(int i=0;i<p->channels;i++)
            memcpy(dst[i]+written,(const float *)p->frame->extended_data[i]+p->position,take*sizeof(float));
        p->position+=take;p->decoded+=take;written+=take;
    }
    NEED(!stopping,"Comparison stopped.");
    return 0;
}
static void estimate_lag(int channels,int n,int rate){
    if(sound.estimated)return;
    int radius=FFMIN(BC_LAG,FFMIN(rate/16,n/5));
    if(radius<32)return;
    int span=n-2*radius;
    // Choose an active channel and require energy in both inputs. Leading
    // silence and constant signals are not enough evidence for a shift.
    int channel=-1;
    double activity=0;
    for(int c=0;c<channels;c++){
        double ax=0,bx=0,aa=0,bb=0;
        for(int i=radius;i<radius+span;i++){
            double a=wave[0][c][i],b=wave[1][c][i];
            ax+=a;bx+=b;aa+=a*a;bb+=b*b;
        }
        double energy=FFMIN(aa-ax*ax/span,bb-bx*bx/span);
        if(energy>activity){channel=c;activity=energy;}
    }
    if(channel<0 || activity<span*1e-7)return;
    const float *x=wave[0][channel]+radius,*y=wave[1][channel];
    float dots[2*BC_LAG+1];
    // Evaluate the same number of pairs at every offset.
    vDSP_conv(y,1,x,1,dots,1,2*radius+1,span);
    double xx=0,yy=0;
    for(int i=0;i<span;i++){xx+=(double)x[i]*x[i];yy+=(double)y[i]*y[i];}
    double best=-2,zero=0;
    int lag=0;
    for(int j=0;j<=2*radius;j++){
        double score=xx>0 && yy>1e-8?dots[j]/sqrt(xx*yy):0;
        if(j==radius)zero=score;
        if(score>best+1e-6 || (fabs(score-best)<1e-6 && abs(j-radius)<abs(lag))){
            lag=j-radius;best=score;
        }
        if(j<2*radius)yy+=(double)y[j+span]*y[j+span]-(double)y[j]*y[j];
    }
    // Conservative heuristic for the diagnostic. It has no effect on the
    // match verdict. A periodic waveform can have several plausible offsets.
    if(best>.80){
        sound.estimated=1;
        sound.offset=best>zero+.002?lag:0;
    }
}
static int measure_sound(Energy *m,int offset,int probe){
    for(int i=0;i<2;i++){
        end_track(source+i);
        CALL(open_track(source+i,1));
        NEED(source[i].sound_count==1 && source[i].channels>0 && source[i].channels<=2 &&
             source[i].audio_length>0 && source[i].whole_samples && source[i].standard_layout,"Invalid audio format.");
    }
    if(offset>0)CALL(audio_read(source+1,offset,wave[1]));
    if(offset<0)CALL(audio_read(source,-offset,wave[0]));
    int64_t limit=FFMIN(source[0].audio_length+FFMIN(0,offset),source[1].audio_length-FFMAX(0,offset));
    int channels=source[0].channels;
    NEED(limit>0 && source[1].channels==channels,"No common AAC samples.");
    while(m->n<limit){
        int count=(int)FFMIN((int64_t)BC_BLOCK,limit-m->n);
        CALL(audio_read(source,count,wave[0]));
        CALL(audio_read(source+1,count,wave[1]));
        for(int c=0;c<channels;c++){
            const float *x=wave[0][c],*y=wave[1][c];
            double xx=0,yy=0,xy=0,ss=0;
            int different=0;
            for(int i=0;i<count;i++){
                double a=x[i],b=y[i],delta=a-b;
                xx+=a*a;yy+=b*b;xy+=a*b;ss+=delta*delta;
                different+=a!=b;
                if(fabs(delta)>m->peak)m->peak=(float)fabs(delta);
            }
            NEED(isfinite(ss) && isfinite(xx) && isfinite(yy),"Invalid decoded audio.");
            m->left[c]+=xx;m->right[c]+=yy;m->product[c]+=xy;m->delta[c]+=ss;m->changed+=different;
        }
        if(probe && m->changed)estimate_lag(channels,count,source[0].rate);
        m->n+=count;
    }
    return 0;
}
static double correlation(const Energy *v,int i){
    if(!v->delta[i])return 1.;
    double d=sqrt(v->left[i]*v->right[i]);
    return d?fmin(1.,fmax(-1.,v->product[i]/d)):0;
}
static int check_audio(void){
    Input *a=source,*b=source+1;
    if(!a->sound_count && !b->sound_count){sound.status="silent";sound.exact=1;return 0;}
    if(!a->sound_count || !b->sound_count){sound.status="missingTrack";return 0;}
    if(a->sound_count!=1 || b->sound_count!=1 || !a->standard_layout || !b->standard_layout ||
       !a->whole_samples || !b->whole_samples ||
       a->sound_codec!=AV_CODEC_ID_AAC || b->sound_codec!=AV_CODEC_ID_AAC ||
       a->rate<8000 || a->rate>192000 || a->channels<1 || a->channels>2 ||
       a->rate!=b->rate || a->channels!=b->channels || a->audio_length<=0 || b->audio_length<=0 ||
       a->audio_start==AV_NOPTS_VALUE || b->audio_start==AV_NOPTS_VALUE){
        sound.status="unsupported";return 0;
    }
    sound.paired=1;
    CALL(measure_sound(&sound.raw,0,1));
    sound.exact=!sound.raw.changed && a->audio_length==b->audio_length && a->audio_start==b->audio_start;
    sound.status=sound.exact?"identical":(a->audio_length!=b->audio_length || a->audio_start!=b->audio_start)?"timing":"different";
    // If the common samples are equal, their waveform displacement is zero
    // even when the container starts the tracks at different times.
    if(!sound.raw.changed)sound.estimated=1;
    if(sound.offset){
        CALL(measure_sound(&sound.aligned,sound.offset,0));
    }else sound.aligned=sound.raw;
    return 0;
}
static void print_audio(void){
    Input *a=source,*b=source+1;
    printf("\"audio\":{\"status\":\"%s\",\"tracks\":[%d,%d]",sound.status,a->sound_count,b->sound_count);
    if(sound.paired){
        printf(",\"sampleRate\":%d,\"channels\":%d,\"lengths\":[%"PRId64",%"PRId64"],"
               "\"starts\":[%"PRId64",%"PRId64"],\"comparedPerChannel\":%"PRId64",\"changedSamples\":%"PRId64","
               "\"peakDifference\":%.10g,\"offsetSamples\":",
               a->rate,a->channels,a->audio_length,b->audio_length,a->audio_start,b->audio_start,
               sound.raw.n,sound.raw.changed,sound.raw.peak);
        if(sound.estimated || sound.exact)printf("%d",sound.offset);
        else printf("null");
        printf(",\"presentationOffsetSamples\":");
        if(sound.estimated || sound.exact)printf("%"PRId64,b->audio_start-a->audio_start+sound.offset);
        else printf("null");
        printf(",\"rmsDifference\":[");
        for(int j=0;j<a->channels;j++)printf("%s%.12g",j?",":"",sqrt(sound.raw.delta[j]/sound.raw.n));
        printf("],\"correlation\":[");
        for(int j=0;j<a->channels;j++)printf("%s%.12g",j?",":"",correlation(&sound.raw,j));
        printf("],\"alignedComparedPerChannel\":%"PRId64",\"alignedCorrelation\":[",sound.aligned.n);
        for(int j=0;j<a->channels;j++)printf("%s%.12g",j?",":"",correlation(&sound.aligned,j));
        printf("]");
    }
    putchar('}');
}
