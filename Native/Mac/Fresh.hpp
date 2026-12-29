#pragma once
#include "Movie.hpp"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace blood {
// Transport from verified source cuts or completed Premiere renders.
// The host still owns each progress callback, audio mix and file commit.
class Fresh {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Fresh();
    ~Fresh();
    Fresh(const Fresh&)=delete;
    Fresh& operator=(const Fresh&)=delete;
    bool start(const std::string& source,const std::string& ranges,Plan plan,std::function<void()> heartbeat,bool match=false,
               const std::vector<std::string>& chain={});
    bool startFrames(Plan plan);
    // Serialize on the export callback. The host retains all PPix ownership.
    bool submit(Movie& writer,const Planar* planar,const void* rgb,int64_t stride,Layout layout,int64_t count);
    int64_t submitted()const;
    bool drain(Movie& writer);
    const std::string& error() const;
    CMVideoFormatDescriptionRef format()const;
    bool next(Movie& writer,bool first);
    bool finish();
};
}
