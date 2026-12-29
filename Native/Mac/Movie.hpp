#pragma once
#include "BloodStream.h"
#include <cstdint>
#include <memory>
#include <CoreMedia/CoreMedia.h>
#include <string>

namespace blood {
using Plan = bloodstream_Stream;
enum class Layout { ARGB, InvertedBGRA, BGRA, InvertedBGRX };
enum class PCM { Float, Short, UnsignedByte, PlanarFloat };
struct Planar {
    const uint8_t* y;
    const uint8_t* cb;
    const uint8_t* cr;
    int32_t yPitch, cbPitch, crPitch;
    // In NV12 the second plane contains UV pairs. The third must be absent.
    bool interleaved=false;
    bool advance(Plan& p,int64_t index,int64_t count) const {
        if(!y || !cb)return false;
        if(interleaved)return !cr && !crPitch &&
            be_stream_nv12(&p,index,count,yPitch,cbPitch)==1 && !benc_last_trap_code();
        return cr && be_stream_i420(&p,index,count,yPitch,cbPitch,crPitch)==1 && !benc_last_trap_code();
    }
};
struct Movie {
    Movie();
    ~Movie();
    Movie(const Movie&) = delete;
    Movie& operator=(const Movie&) = delete;
    // Writer calls are serialized by the host adapter per job.
    void reserveForHost(int requested);
    bool start(const std::string& path, Plan config, CMVideoFormatDescriptionRef format=nullptr, bool constantRate=false, bool quality=false, int adobeKbps=0);
    // Only a detached AEIO range can end a fraction of one host tick late.
    bool permitPartialEnd(int64_t ticks, int64_t timebase);
    bool packet(CMSampleBufferRef buffer, int64_t expected, int64_t actual, int64_t duration, bool first, bool idr, bool reordered=false);
    bool frame(int64_t index, int64_t count, const void* data, int64_t rowBytes,
               int64_t bytes, Layout layout);
    bool frame420(int64_t index, const Planar& data, int64_t count=1);
    bool audio(int64_t index, int64_t samples, const void* data, PCM packing, const float* right = nullptr);
    bool finish();
    void cancel();
    const Plan& plan() const { return clock; }
    const std::string& error() const { return message; }
    bool fail(const std::string& reason);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    Plan clock{};
    std::string message;
};
}
