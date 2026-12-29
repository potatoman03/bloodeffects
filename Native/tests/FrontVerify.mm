// The fixture generator leaves one private metadata track in its output.
// Exercise exactly the reservation checker used by the native exporter.
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include "Movie.hpp"
#include "FrontIndex.hpp"
int main(int argc,char**argv){
    if(argc!=3)return 2;
    return !blood::index::complete(argv[1],std::stoul(argv[2]),true);
}
