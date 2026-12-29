// Closed-GOP H.264 with two decode lead frames. A rolling window proves a
// one-to-one display timeline without storing the movie's presentation map.
static int accept_picture(Presentation *window,int64_t pts,int64_t dts,int64_t limit,int key){
    if(pts<window->next || pts>=limit || pts<dts || pts-window->next>=64)return 0;
    if(key && (window->pending || pts!=window->next || dts+2!=pts))return 0;
    uint64_t mask=UINT64_C(1)<<(pts-window->next);
    if(window->pending&mask)return 0;
    window->pending|=mask;
    while(window->pending&1){
        window->pending>>=1;
        window->next++;
    }
    return 1;
}
static int closed_window(const Presentation *window,int64_t count){
    return window->pending==0 && window->next==count;
}
static int index_grid(AVStream *s){
    if(s->codecpar->video_delay!=2 || avformat_index_get_entries_count(s)!=job.total ||
        !s->time_base.num || s->time_base.den<=0)return 0;
    for(int i=0;i<job.total;i++){
        const AVIndexEntry *e=avformat_index_get_entry(s,i);
        if(cancelled || !e || e->flags&AVINDEX_DISCARD_FRAME || (!i && !(e->flags&AVINDEX_KEYFRAME)) ||
           e->size<=0 || av_compare_ts(e->timestamp,s->time_base,i-2,job.period))return 0;
    }
    return 1;
}
static int indexed_key(int64_t frame) {
    if(frame<0 || frame>=job.total)return 0;
    const AVIndexEntry *e=avformat_index_get_entry(job.video,(int)frame);
    return e && (e->flags&AVINDEX_KEYFRAME);
}
