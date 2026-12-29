#pragma once
// Header space for AVAssetWriter jobs. Premiere can insert
// embedded XMP without relocating a multi-GB mdat. Only a private, newly
// written file is modified. The padding is removed before publication.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
namespace blood::index {
using Byte=uint8_t;
using FileBytes=std::vector<Byte>;
inline uint64_t number(const Byte* src, size_t n=4){
    uint64_t result=0;
    for(size_t i=0;i<n;i++)result=(result<<8)|src[i];
    return result;
}
inline void writeNumber(Byte* dst,uint64_t value,size_t n=4){
    while(n){dst[--n]=Byte(value);value>>=8;}
}
struct File {
    int fd;
    ~File(){if(fd>=0)close(fd);}
    bool transfer(bool writing,size_t pos,Byte* buf,size_t size){
        while(size){
            auto n=writing ? pwrite(fd,buf,size,off_t(pos)) : pread(fd,buf,size,off_t(pos));
            if(n<0 && errno==EINTR)continue;
            if(n<=0)return false;
            size-=size_t(n);pos+=size_t(n);buf+=size_t(n);
        }
        return true;
    }
    bool read(size_t offset,Byte* buf,size_t n){return transfer(false,offset,buf,n);}
    bool write(size_t offset,Byte* buf,size_t n){return transfer(true,offset,buf,n);}
};
struct Atom {
    size_t begin=0,at=0,end=0;
    size_t payload()const{return end-at;}
    bool parse(const Byte *header,size_t pos,size_t limit){
        if(pos>limit || limit-pos<8)return false;
        uint64_t length=number(header);
        size_t skip=8;
        if(length==1){
            if(limit-pos<16)return false;
            length=number(header+8,8);skip=16;
        }
        if(length<skip || length>limit-pos)return false;
        begin=pos;at=pos+skip;end=pos+size_t(length);
        return true;
    }
    bool read(File& f,size_t pos,size_t limit,const char* tag){
        Byte header[16]={};
        return pos<=limit && f.read(pos,header,std::min<size_t>(16,limit-pos)) &&
               parse(header,pos,limit) && !std::memcmp(header+4,tag,4);
    }
    bool child(const FileBytes& buf,const char *tag,Atom& result)const{
        bool found=false;
        if(end>buf.size())return false;
        for(size_t i=at;i<end;){
            Atom item;
            if(!item.parse(buf.data()+i,i,end))return false;
            if(!std::memcmp(buf.data()+i+4,tag,4)){
                if(found)return false;
                result=item;found=true;
            }
            i=item.end;
        }
        return found;
    }
};
inline size_t allowance(const Plan& p,int requested){
    if(requested<=0)return 0;
    // The audio and video index include sizes and up to 64-bit offsets.
    // For very long timelines leave the original layout to AVAssetWriter.
    uint64_t sound=p.channels?(p.total_samples+1023)/1024:0;
    uint64_t total=uint64_t(requested)+65536+uint64_t(p.frames)*32+sound*16;
    if(total>(8u<<20))return 0;
    return size_t((total+16383)&~uint64_t(16383));
}
// Place a temporary, length-prefixed AVC filler NAL ahead of the first
// sync picture in the staging file. No dummy frame, change of duration,
// change of rate control or second pass over the movie is needed.
inline CMSampleBufferRef padded(CMSampleBufferRef image,const CMSampleTimingInfo& timing,size_t pad){
    if(pad<16 || pad>(8u<<20) || CMSampleBufferGetNumSamples(image)!=1)return nullptr;
    auto data=CMSampleBufferGetDataBuffer(image);
    auto desc=CMSampleBufferGetFormatDescription(image);
    if(!data || !desc)return nullptr;
    auto n=CMBlockBufferGetDataLength(data);
    if(n<5 || n>(32u<<20))return nullptr;
    CMBlockBufferRef block=nullptr;
    CMSampleBufferRef out=nullptr;
    auto size=pad+n;
    if(CMBlockBufferCreateWithMemoryBlock(nullptr,nullptr,size,nullptr,nullptr,0,size,
        kCMBlockBufferAssureMemoryNowFlag,&block) || !block)return nullptr;
    struct Free { CMBlockBufferRef p;~Free(){CFRelease(p);} } freeOnExit{block};
    char *raw=nullptr;size_t contiguous=0;
    if(CMBlockBufferGetDataPointer(block,0,&contiguous,nullptr,&raw) || !raw || contiguous!=size)return nullptr;
    auto b=reinterpret_cast<Byte*>(raw);
    writeNumber(b,pad-4);b[4]=12;std::memset(b+5,0xff,pad-6);b[pad-1]=0x80;
    if(CMBlockBufferCopyDataBytes(data,0,n,b+pad))return nullptr;
    if(CMSampleBufferCreateReady(nullptr,block,desc,1,1,&timing,1,&size,&out))return nullptr;
    return out;
}
// Locate the video sample table and adjust just its first size and
// first chunk position. Every other payload is already at its final
// address. Account for a possible leading chunk of interleaved audio.
inline bool retable(FileBytes& buf,const Atom& mdat,size_t pad,size_t& videoStart){
    Atom moov;
    if(!moov.parse(buf.data(),0,buf.size()) || moov.end!=buf.size() ||
       std::memcmp(buf.data()+4,"moov",4))return false;
    bool video=false,sound=false;
    for(size_t start=moov.at;start<moov.end;){
        Atom track,media,handler,minf,table,offsets,sizes;
        if(!track.parse(buf.data()+start,start,moov.end))return false;
        start=track.end;
        if(std::memcmp(buf.data()+track.begin+4,"trak",4))continue;
        if(!track.child(buf,"mdia",media) || !media.child(buf,"hdlr",handler) || handler.payload()<12 ||
           !media.child(buf,"minf",minf) || !minf.child(buf,"stbl",table))return false;
        auto kind=buf.data()+handler.at+8;
        bool picture=!std::memcmp(kind,"vide",4);
        if(!picture && std::memcmp(kind,"soun",4))return false;
        if(picture?video:sound)return false;
        size_t width=4;
        if(!table.child(buf,"stco",offsets)){
            if(!table.child(buf,"co64",offsets))return false;
            width=8;
        }
        if(offsets.payload()<8+width || number(buf.data()+offsets.at+4)*width!=offsets.payload()-8)return false;
        auto off=buf.data()+offsets.at+8;
        if(picture){
            video=true;
            videoStart=size_t(number(off,width));
            if(videoStart<mdat.at || videoStart>mdat.end || mdat.end-videoStart<pad+5 ||
               videoStart-mdat.at>4u*1024*1024 || (width==4 && videoStart+pad>UINT32_MAX))return false;
            if(!table.child(buf,"stsz",sizes) || sizes.payload()<12)return false;
            auto field=buf.data()+sizes.at+4;
            auto count=number(field+4);
            if(!count)return false;
            if(number(field)==0){
                if(sizes.payload()!=12+count*4)return false;
                field+=8;
            }else if(count!=1 || sizes.payload()!=12)return false;
            size_t initial=size_t(number(field));
            if(initial<pad+5 || initial>mdat.end-videoStart)return false;
            writeNumber(field,initial-pad);
            writeNumber(off,videoStart+pad,width);
        }else sound=true;
    }
    if(!video)return false;
    // Recheck every chunk against the private mdat. If an audio chunk
    // precedes the first video, it moves right with that first entry.
    for(size_t start=moov.at;start<moov.end;){
        Atom track,media,handler,minf,table,offsets;
        if(!track.parse(buf.data()+start,start,moov.end))return false;
        start=track.end;
        if(std::memcmp(buf.data()+track.begin+4,"trak",4))continue;
        if(!track.child(buf,"mdia",media) || !media.child(buf,"hdlr",handler) ||
           !media.child(buf,"minf",minf) || !minf.child(buf,"stbl",table))return false;
        bool picture=!std::memcmp(buf.data()+handler.at+8,"vide",4);
        size_t width=table.child(buf,"stco",offsets)?4:8;
        if(width==8 && !table.child(buf,"co64",offsets))return false;
        for(size_t k=offsets.at+8;k<offsets.end;k+=width){
            auto *ptr=buf.data()+k;
            auto offset=number(ptr,width);
            if(!picture && offset>=mdat.at && offset<videoStart){
                if(width==4 && offset+pad>UINT32_MAX)return false;
                writeNumber(ptr,offset+pad,width);
            }else if(offset<videoStart+pad || offset>=mdat.end)return false;
        }
    }
    return true;
}
// Hardware jobs send raw pixels to AVAssetWriter. Reserve one boxed
// metadata sample in the private movie so the hardware compression session
// sees exactly the original frames and timestamps. The track and its data
// disappear together at finish. Only bytes before this sample can move.
struct Placeholder {
    AVAssetWriterInput *track=nil;
    AVAssetWriterInputMetadataAdaptor *prefix=nil;
    NSString *identifier=@"mdta/local.bloodencoder.reserve";
    NSString *type=(__bridge NSString*)kCMMetadataBaseDataType_RawData;
    bool prepare(AVAssetWriter *out){
        CMMetadataFormatDescriptionRef fmt=nullptr;
        NSArray *schema=@[@{
            (__bridge id)kCMMetadataFormatDescriptionMetadataSpecificationKey_Identifier:identifier,
            (__bridge id)kCMMetadataFormatDescriptionMetadataSpecificationKey_DataType:type}];
        OSStatus rc=CMMetadataFormatDescriptionCreateWithMetadataSpecifications(
            kCFAllocatorDefault,kCMMetadataFormatType_Boxed,(__bridge CFArrayRef)schema,&fmt);
        if(rc || !fmt)return false;
        track=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeMetadata outputSettings:nil sourceFormatHint:fmt];
        CFRelease(fmt);
        if(!track || ![out canAddInput:track])return false;
        prefix=[AVAssetWriterInputMetadataAdaptor assetWriterInputMetadataAdaptorWithAssetWriterInput:track];
        if(!prefix)return false;
        [out addInput:track];
        return true;
    }
    bool append(const Plan& p,size_t length){
        if(!track || !prefix || length<16 || length>(8u<<20))return false;
        AVMutableMetadataItem *note=[AVMutableMetadataItem metadataItem];
        note.identifier=identifier;
        note.dataType=type;
        auto bytes=[NSMutableData dataWithLength:length-8];
        if(!bytes || !bytes.mutableBytes)return false;
        std::memset(bytes.mutableBytes,0xBC,bytes.length);
        note.value=bytes;
        CMTimeRange when=CMTimeRangeMake(kCMTimeZero,CMTimeMake(p.scale,int32_t(p.fps)));
        auto group=[[AVTimedMetadataGroup alloc] initWithItems:@[note] timeRange:when];
        if(!track.readyForMoreMediaData || ![prefix appendTimedMetadataGroup:group])return false;
        [track markAsFinished];
        return true;
    }
};
// Validate the table against its own sample sizes. A chunk must be
// wholly before or wholly after the private range, even with B frames.
inline bool correctOffsets(FileBytes& buf,const Atom& table,const Atom& data,
                           size_t offset,size_t length){
    Atom offsets,sizes,runs;
    size_t width=table.child(buf,"stco",offsets)?4:8;
    if((width==8 && !table.child(buf,"co64",offsets)) ||
       !table.child(buf,"stsz",sizes) || !table.child(buf,"stsc",runs))return false;
    if(offsets.payload()<8+width || sizes.payload()<12 || runs.payload()<20)return false;
    auto* base=buf.data();
    const auto chunks=number(base+offsets.at+4);
    const auto fixed=number(base+sizes.at+4),count=number(base+sizes.at+8);
    const auto entries=number(base+runs.at+4);
    if(!chunks || !count || !entries || entries>chunks || count>100000000 ||
       offsets.payload()!=8+width*chunks || runs.payload()!=8+12*entries ||
       sizes.payload()!=12+(fixed?0:4*count))return false;
    size_t sample=0,last=data.at;
    for(size_t i=0;i<entries;i++){
        const auto* row=base+runs.at+8+12*i;
        const auto first=number(row),n=number(row+4);
        const auto next=i+1==entries?chunks+1:number(row+12);
        if(!n || first<1 || (!i && first!=1) || next<=first || next>chunks+1 ||
           number(row+8)!=1)return false;
        for(size_t j=first;j<next;j++){
            auto* entry=base+offsets.at+8+(j-1)*width;
            const auto position=number(entry,width);
            if(position<last || position>=data.end || n>count-sample)return false;
            uint64_t bytes=fixed*n;
            if(!fixed){
                for(size_t k=sample;k<sample+n;k++)bytes+=number(base+sizes.at+12+4*k);
            }
            if(!bytes || bytes>data.end-position)return false;
            last=position+bytes;
            if(position<offset){
                if(last>offset || (width==4 && position+length>UINT32_MAX))return false;
                writeNumber(entry,position+length,width);
            }else if(position<offset+length)return false;
            sample+=n;
        }
    }
    return sample==count;
}
inline bool detach(FileBytes& buf,const Atom& data,size_t pad,size_t& start){
    Atom movie,privateTrack,video,audio;
    if(buf.size()<8 || !movie.parse(buf.data(),0,buf.size()) || movie.end!=buf.size() ||
       movie.at!=8 || std::memcmp(buf.data()+4,"moov",4))return false;
    for(size_t pos=movie.at;pos<movie.end;){
        Atom item,media,handler,minf,table;
        if(!item.parse(buf.data()+pos,pos,movie.end))return false;
        pos=item.end;
        if(std::memcmp(buf.data()+item.begin+4,"trak",4))continue;
        if(!item.child(buf,"mdia",media) || !media.child(buf,"hdlr",handler) || handler.payload()<12 ||
           !media.child(buf,"minf",minf) || !minf.child(buf,"stbl",table))return false;
        auto kind=buf.data()+handler.at+8;
        if(!std::memcmp(kind,"vide",4)){
            if(video.end)return false;
            video=table;
        }else if(!std::memcmp(kind,"soun",4)){
            if(audio.end)return false;
            audio=table;
        }else{
            if(privateTrack.end || std::memcmp(kind,"meta",4))return false;
            Atom offsets,sizes,desc,runs;
            size_t width=table.child(buf,"stco",offsets)?4:8;
            if((width==8 && !table.child(buf,"co64",offsets)) ||
               !table.child(buf,"stsd",desc) || !table.child(buf,"stsz",sizes) ||
               !table.child(buf,"stsc",runs))return false;
            constexpr char key[]="mdtalocal.bloodencoder.reserve";
            if(desc.payload()<16 || std::memcmp(buf.data()+desc.at+12,"mebx",4) ||
               std::search(buf.begin()+desc.at,buf.begin()+desc.end,key,key+sizeof(key)-1)==buf.begin()+desc.end ||
               sizes.payload()!=12 || number(buf.data()+sizes.at+4)!=pad || number(buf.data()+sizes.at+8)!=1 ||
               runs.payload()!=20 || number(buf.data()+runs.at+4)!=1 || number(buf.data()+runs.at+8)!=1 ||
               number(buf.data()+runs.at+12)!=1 || number(buf.data()+runs.at+16)!=1 ||
               offsets.payload()!=8+width || number(buf.data()+offsets.at+4)!=1)return false;
            start=number(buf.data()+offsets.at+8,width);
            if(start<data.at || start>data.end || pad>data.end-start || start-data.at>(64u<<20))return false;
            privateTrack=item;
        }
    }
    if(!privateTrack.end || !video.end || !correctOffsets(buf,video,data,start,pad) ||
       (audio.end && !correctOffsets(buf,audio,data,start,pad)))return false;
    buf.erase(buf.begin()+privateTrack.begin,buf.begin()+privateTrack.end);
    writeNumber(buf.data(),buf.size());
    return true;
}
// Validate all atom lengths, sample indices and the exact filler bytes
// before writing a single byte. Refuse unexpected writer layouts.
inline bool complete(const std::string& path,size_t pad,bool metadata=false){
    if(!pad)return true;
    if(pad<16 || pad>8u*1024*1024)return false;
    File f{open(path.c_str(),O_RDWR|O_CLOEXEC|O_NOFOLLOW)};
    struct stat st{};
    if(f.fd<0 || fstat(f.fd,&st) || !S_ISREG(st.st_mode) || st.st_nlink!=1 || st.st_size<64)return false;
    size_t length=size_t(st.st_size);
    Atom type,data,moov;
    if(!type.read(f,0,length,"ftyp") || !data.read(f,type.end,length,"mdat") ||
       !moov.read(f,data.end,length,"moov") || moov.end!=length ||
       data.payload()<pad+5 || moov.end-moov.begin>64u*1024*1024)return false;
    FileBytes index(moov.end-moov.begin);
    size_t placeholder=0;
    if(!f.read(moov.begin,index.data(),index.size()))return false;
    if(metadata){
        if(!detach(index,data,pad,placeholder))return false;
    }else if(!retable(index,data,pad,placeholder))return false;
    FileBytes fill(pad);
    if(!f.read(placeholder,fill.data(),pad))return false;
    if(metadata){
        if(number(fill.data())!=pad || number(fill.data()+4)!=1 ||
           !std::all_of(fill.begin()+8,fill.end(),[](Byte v){return v==0xBC;}))return false;
    }else if(number(fill.data())!=pad-4 || fill[4]!=12 || fill.back()!=0x80 ||
             !std::all_of(fill.begin()+5,fill.end()-1,[](Byte v){return v==255;}))return false;
    FileBytes leading(placeholder-data.at);
    if(!f.read(data.at,leading.data(),leading.size()))return false;
    // Normally the entire index moves to the front with the rest reserved
    // for the host's metadata. An unexpectedly dense index stays at the end.
    const bool move=index.size()+8<=pad;
    std::fill(fill.begin(),fill.end(),Byte(0));
    size_t pos=move?index.size():0;
    if(move)std::copy(index.begin(),index.end(),fill.begin());
    writeNumber(fill.data()+pos,pad-pos);
    std::memcpy(fill.data()+pos+4,"free",4);
    Byte header[16]={};
    size_t headerSize=data.at-data.begin;
    size_t bytes=data.end-data.begin-pad;
    std::memcpy(header+4,"mdat",4);
    if(headerSize==16){writeNumber(header,1);writeNumber(header+8,bytes,8);}
    else writeNumber(header,bytes);
    if(!f.write(data.begin,fill.data(),pad) ||
       !f.write(data.begin+pad,header,headerSize) ||
       !f.write(data.at+pad,leading.data(),leading.size()))return false;
    if(move){
        if(ftruncate(f.fd,off_t(data.end)))return false;
    }else if(!f.write(moov.begin,index.data(),index.size()) ||
             (metadata && ftruncate(f.fd,off_t(moov.begin+index.size()))))return false;
    Atom final,content;
    auto end=move?data.end:moov.begin+index.size();
    if(!content.read(f,data.begin+pad,end,"mdat") || content.end!=data.end ||
       !final.read(f,move?data.begin:moov.begin,end,"moov") ||
       final.end-final.begin!=index.size())return false;
    // Detect delayed write failures before allowing the public rename.
    int fd=f.fd;f.fd=-1;
    return !close(fd);
}
}
