#pragma once
#include "Movie.hpp"
#include <CoreMedia/CoreMedia.h>
#include <cstdint>
#include <memory>
#include <string>
namespace blood {
struct NativePicture {
    const uint8_t* y;
    const uint8_t* uv;
    int32_t yPitch,uvPitch;
};
// Only reads a single approved local source. It never resolves references
// to external media, opens a URL supplied by a movie, or reads source audio.
class Compressed {
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::string message;
    bool fail(const char* reason);
public:
    Compressed();
    ~Compressed();
    Compressed(const Compressed&)=delete;
    Compressed& operator=(const Compressed&)=delete;
    // Only the fresh encoder may infer missing primaries/transfer on a
    // tagged 709 matrix. Compressed passthrough requires all three tags.
    bool open(const std::string& path,const Plan& target,bool fresh=false);
    bool begin(int64_t first,int64_t count);
    bool matches(int64_t frame,const Planar& expected,const NativePicture* decoded=nullptr);
    bool next(Movie& writer);
    bool unchanged() const;
    CMVideoFormatDescriptionRef format() const;
    const std::string& error()const{return message;}
};
}
