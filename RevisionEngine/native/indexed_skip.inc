// No data is moved for retained groups on a clone. The complete input
// presentation map and extents were checked before the clone was created.
static int indexed_skip(int64_t stop){
    REQUIRE(job.at==job.written && job.incoming==job.at && indexed.next==job.at &&
        job.at<stop && stop<=job.total && !job.encoder && !job.decoder &&
        indexed_key(job.at) && (stop==job.total || indexed_key(stop)) &&
        closed_window(&job.read_order,job.at) && closed_window(&job.write_order,job.at),
        "Invalid independent picture range");
    // A container sync flag alone does not prove a clean join.
    for(int64_t i=job.at;i<stop;i++)if(indexed.keys[i]){
        if(indexed_read(job.packet,i)<0)return -1;
        REQUIRE(check_insert(job.packet,1),"Original sync sample is not an independent AVC picture");
    }
    av_packet_unref(job.packet);
    job.copied+=stop-job.at;
    job.at=job.written=job.incoming=indexed.next=stop;
    job.read_order.next=job.write_order.next=stop;
    job.need_idr=1;
    if(job.progress)fprintf(stderr,"progress %"PRId64" %"PRId64"\n",job.at,job.total);
    return 0;
}
