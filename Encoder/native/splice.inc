/* H.264 fast splice. Only the 4-byte AVCC single-SPS, single-PPS subset
 * produced by compatible encoders is accepted. A mismatch aborts the export.
 * Unchanged ranges are never decoded. Each rendered run starts with an IDR. */
#include <libavutil/intreadwrite.h>

typedef struct {
    const uint8_t *sps, *pps;
    size_t sps_size, pps_size;
} SpliceConfig;

static int splice_parse_avcc(const uint8_t *a, size_t n, SpliceConfig *cfg) {
    if (!a || n < 11 || a[0] != 1 || (a[4] & 3) != 3 || (a[5] & 31) != 1)
        return AVERROR_INVALIDDATA;
    size_t sps = AV_RB16(a + 6);
    if (!sps || sps > n - 11 || (a[8] & 31) != 7 || a[8 + sps] != 1)
        return AVERROR_INVALIDDATA;
    size_t pps = AV_RB16(a + 9 + sps);
    size_t off = 11 + sps;
    if (!pps || pps > n - off || (a[off] & 31) != 8)
        return AVERROR_INVALIDDATA;
    /* Optional high profile extension. Only 8-bit 4:2:0, no SPS extension. */
    size_t extra = n - off - pps;
    if (extra && (extra != 4 || (a[n - 4] & 3) != 1 || (a[n - 3] & 7) ||
                  (a[n - 2] & 7) || a[n - 1])) return AVERROR_INVALIDDATA;
    *cfg = (SpliceConfig){a+8, a+off, sps, pps};
    return 0;
}

/* Extract one NAL at a time, including support for three-byte start codes. */
static int splice_next_nal(const uint8_t **data, size_t *len,
                           const uint8_t **nal, size_t *size) {
    const uint8_t *p = *data;
    size_t n = *len, start = 0;
    if (!n) return 0;
    while (start < n && !p[start]) ++start;
    if (start < 2 || start == n || p[start] != 1 || ++start >= n)
        return AVERROR_INVALIDDATA;
    size_t i = start;
    for (; i + 2 < n; ++i) {
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) break;
    }
    if (i + 2 >= n) i = n;
    *data = p + i;
    *len = n - i;
    while (i > start && !p[i-1]) --i;
    if (i == start || (p[start] & 0x80)) return AVERROR_INVALIDDATA;
    *nal = p + start;
    *size = i - start;
    return 1;
}

static int splice_match(const SpliceConfig *config, const uint8_t *nal, size_t sz) {
    if (!sz) return 0;
    switch (nal[0] & 31) {
    case 7: return sz == config->sps_size && !memcmp(nal, config->sps, sz);
    case 8: return sz == config->pps_size && !memcmp(nal, config->pps, sz);
    default: return 0;
    }
}

static int splice_compatible(const AVCodecParameters *src, const AVCodecContext *enc,
                             SpliceConfig *cfg) {
    if (!src || !enc || src->codec_id != AV_CODEC_ID_H264 ||
        src->codec_tag != MKTAG('a','v','c','1') || src->video_delay ||
        enc->codec_id != AV_CODEC_ID_H264 || enc->max_b_frames || enc->has_b_frames ||
        src->width != enc->width || src->height != enc->height ||
        src->extradata_size <= 0 || enc->extradata_size <= 0 ||
        !enc->extradata || splice_parse_avcc(src->extradata,src->extradata_size,cfg)<0)
        return 0;
    const uint8_t *p = enc->extradata, *nal = NULL;
    size_t n = enc->extradata_size, size;
    if (p[0] == 1) {
        SpliceConfig other;
        return splice_parse_avcc(p,n,&other) == 0 &&
               splice_match(cfg,other.sps,other.sps_size) &&
               splice_match(cfg,other.pps,other.pps_size);
    }
    int seen = 0;
    while (n) {
        if (splice_next_nal(&p,&n,&nal,&size) != 1 || !splice_match(cfg,nal,size))
            return 0;
        int bit = (nal[0] & 31) == 7 ? 1 : 2;
        if (seen & bit) return 0;
        seen |= bit;
    }
    return seen == 3;
}

/* libavcodec's VideoToolbox encoder uses Annex B. A muxer initialized with
 * avcC expects length prefixes even for the newly compressed access units. */
static int pack_picture(AVPacket *pkt, const SpliceConfig *cfg, int first, int reordered) {
    if (!pkt || !pkt->data || pkt->size < 4 || (!reordered && pkt->dts != pkt->pts))
        return AVERROR_INVALIDDATA;
    const uint8_t *p = pkt->data, *nal;
    size_t n = pkt->size, size;
    int has_pic = 0, idr = 0;
    uint8_t *buf = av_malloc((size_t)pkt->size * 2);
    if (!buf) return AVERROR(ENOMEM);
    size_t pos = 0;
    int err = AVERROR_INVALIDDATA;
    while (n) {
        if (splice_next_nal(&p,&n,&nal,&size) != 1) goto done;
        int type = nal[0] & 31;
        if (type == 7 || type == 8) {
            if (!splice_match(cfg,nal,size)) goto done;
            continue;
        }
        if (type == 1 || type == 5) {
            has_pic = 1;
            idr |= type == 5;
        } else if (type != 6 && type != 9 && type != 12) goto done;
        if (pos + 4 + size > (size_t)pkt->size * 2 || pos + 4 + size > INT_MAX)
            goto done;
        AV_WB32(buf+pos, size);
        memcpy(buf+pos+4,nal,size);
        pos += size + 4;
    }
    if (!has_pic || (first && !idr) || !!(pkt->flags & AV_PKT_FLAG_KEY) != idr)
        goto done;
    err = av_packet_make_writable(pkt);
    if (err < 0) goto done;
    if ((int)pos > pkt->size) {
        err = av_grow_packet(pkt,(int)pos - pkt->size);
        if (err < 0) goto done;
    } else av_shrink_packet(pkt,(int)pos);
    memcpy(pkt->data,buf,pos);
    err = 0;
done:
    av_free(buf);
    return err;
}

static int splice_pack(AVPacket *pkt,const SpliceConfig *cfg,int first){
    return pack_picture(pkt,cfg,first,0);
}

/* Return end if no independent frame occurs inside this span. A listed
 * random access point is only a hint. The copy path also checks each IDR. */
static int64_t splice_next_sync(AVStream *stream, AVRational period,
                                int64_t first, int64_t end) {
    int64_t target = av_rescale_q(first,period,stream->time_base);
    int index = av_index_search_timestamp(stream,target,0);
    if (index < 0) return end;
    const AVIndexEntry *entry = avformat_index_get_entry(stream,index);
    if (!entry || !(entry->flags & AVINDEX_KEYFRAME)) return end;
    int64_t frame = av_rescale_q(entry->timestamp,stream->time_base,period);
    if (frame < first || frame >= end ||
        av_compare_ts(entry->timestamp,stream->time_base,frame,period) != 0)
        return end;
    return frame;
}
