#pragma once
#include <PrSDKColorManagementSuite.h>
#include <PrSDKVideoSegmentProperties.h>
#include <charconv>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

// Premiere may present the export as a single nested clip. This guard
// recognizes one neutral wrapper over a single, opaque video track. All
// unexpected node types, properties and operators force a normal render.
// It is only entered for explicit source reuse on a full progressive export.
namespace blood {
namespace cuts {
using Str=std::string;
using Key=std::string_view;
struct Properties {
    std::map<Str,Str,std::less<>> values;
    bool invalid=false;
    static inline thread_local Properties* current=nullptr;
    static prSuiteError record(csSDK_int32 cookie,const char* key,const prUTF8Char* raw) noexcept {
        if(!current || cookie!=0x42454354)return 1;
        auto& p=*current;
        try{
            if(!key || !raw || !*key || strnlen(key,129)>128 || p.values.size()>=100){
                p.invalid=true;return 1;
            }
            auto value=reinterpret_cast<const char*>(raw);
            size_t n=strnlen(value,8193);
            if(n>8192 || !p.values.emplace(key,Str(value,n)).second){p.invalid=true;return 1;}
            return 0;
        }catch(...){p.invalid=true;return 1;}
    }
    bool read(const PrSDKVideoSegmentSuite* s,csSDK_int32 id){
        if(current || !s->IterateNodeProperties)return false;
        // The suite's synchronous visitor has a 32-bit cookie. Never truncate a pointer.
        struct Reset{~Reset(){current=nullptr;}} reset;
        current=this;
        return !s->IterateNodeProperties(id,record,0x42454354) && !invalid;
    }
    const Str& get(Key key)const {
        auto it=values.find(key);
        static const Str blank;
        return it==values.end()?blank:it->second;
    }
    int64_t number(Key key)const{
        auto& value=get(key);
        if(value.empty())return -1;
        int64_t x=0;
        auto r=std::from_chars(value.data(),value.data()+value.size(),x);
        return r.ec==std::errc{} && r.ptr==value.data()+value.size() && x>=0?x:-1;
    }
    bool neutral(std::initializer_list<Key> fields)const{
        for(auto key:fields)if(get(key)!="0")return false;
        return true;
    }
    bool allowed(std::initializer_list<Key> common,std::initializer_list<Key> specific={})const{
        for(const auto& pair:values){
            Key key=pair.first;
            if(std::find(common.begin(),common.end(),key)==common.end() &&
               std::find(specific.begin(),specific.end(),key)==specific.end())return false;
        }
        return true;
    }
};
struct Node {
    const PrSDKVideoSegmentSuite* api;
    csSDK_int32 id=0;
    bool live=false;
    Node(const PrSDKVideoSegmentSuite* a):api(a){}
    ~Node(){if(live)api->ReleaseVideoNodeID(id);}
    Node(const Node&)=delete;
    bool child(Node& other){
        PrTime offset=0;
        other.live=!api->AcquireInputNodeID(id,0,&offset,&other.id);
        return other.live && offset==0;
    }
    bool plain(int depth,bool wrapper,PrTime at,PrTime len,PrTime tick){
        const char* want[]={kVideoSegment_NodeType_Compositor,kVideoSegment_NodeType_Clip,kVideoSegment_NodeType_Media};
        char kind[kMaxNodeTypeStringSize+1]{};
        csSDK_int32 inputs=0,ops=0,flags=0;
        prPluginID hash{};
        if(!live || depth<0 || depth>2 || api->GetNodeInfo(id,kind,&hash,&flags) ||
           strcmp(kind,want[depth]) || api->GetNodeInputCount(id,&inputs) || api->GetNodeOperatorCount(id,&ops) ||
           !be_stream_node(depth,wrapper,flags,inputs,ops,0) || benc_last_trap_code())return false;
        if(len<tick || at<0 || len>INT64_MAX-at)return false;
        for(auto rel:{PrTime(0),len-tick}){
            PrTime input=at+rel,mapped=0;
            double rate=0;
            if(api->TransformNodeTime(id,input,&mapped) || input!=mapped ||
                api->GetNodeTimeScale(id,input,&rate) || rate!=1)return false;
        }
        return true;
    }
};
struct Reader{
    const PrSDKVideoSegmentSuite *api;
    const PrSDKColorManagementSuite* color;
    PrTime step,end;
    csSDK_int32 width,height;
    std::vector<SourceSpan>& items;
    PrTimelineID inner=0;
    int64_t clip=-1,length=-1;
    bool reason(const char* why) const {
        if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Cut check: %s.\n",why);
        return false;
    }
    bool rec709(const PrSDKColorSpaceID& token,bool rgb)const{
        PrSDKColorSpaceType type{};
        prSEIColorCodesRec code{};
        return color->GetColorSpaceTypeForColorSpace && color->GetSEIColorCodesForColorSpace &&
            !color->GetColorSpaceTypeForColorSpace(&token,&type) && type==kPrSDKColorSpaceType_SEITags &&
            !color->GetSEIColorCodesForColorSpace(&token,&code) && code.colorPrimariesCode==1 &&
            code.transferCharacteristicCode==1 && code.matrixEquationsCode==(rgb?0:1) &&
            code.bitDepth==(rgb?32:8) && bool(code.isRGB)==rgb && bool(code.isFullRange)==rgb;
    }
    bool sameTimeline(PrTimelineID timeline)const{
        csSDK_int32 x=0,y=0;
        prRect box{};
        prFieldType field{};
        PrTime rate=0;
        PrSDKColorSpaceID token{};
        return !api->GetVideoSegmentsPropertiesExt(timeline,&box,&x,&y,&rate,&field,&token) &&
               x==1 && y==1 && box.right-box.left==width && box.bottom-box.top==height &&
               field==prFieldsNone && rate==step && rec709(token,true);
    }
    bool clipProperties(const Properties& p,bool wrapper){
        if(!p.allowed({"ClipNode::ClipBackwards","ClipNode::ClipSpeed","ClipNode::TrackID",
            "ClipNode::TrackItemStartAsTicks","ClipNode::TrackItemEndAsTicks","ClipNode::UntrimmedDuration",
            "ClipNode::EffectiveTrackItemEndAsTicks","ClipNode::EffectiveTrackItemStartAsTicks",
            "ClipNode::GamutMapControls","EffectNode::ClipName","EffectNode::FileName","EffectNode::MasterClipName"}) ||
            p.get("ClipNode::ClipSpeed")!="1" || p.get("ClipNode::ClipBackwards")!="0" ||
            p.number("ClipNode::TrackID")!=1)return false;
        auto a=p.number("ClipNode::TrackItemStartAsTicks"),b=p.number("ClipNode::TrackItemEndAsTicks");
        if(wrapper && (a!=0 || b!=end || p.number("ClipNode::UntrimmedDuration")!=end))return false;
        return a>=0 && b>a && b<=end && p.number("ClipNode::EffectiveTrackItemStartAsTicks")==a &&
               p.number("ClipNode::EffectiveTrackItemEndAsTicks")==b;
    }
    bool mediaProperties(const Properties& p,bool wrapper){
        std::initializer_list<Key> shared={"MediaNode::ClipBackwards","MediaNode::ClipScaleToFramePolicy",
            "MediaNode::ClipSpeed","MediaNode::DeinterlaceAlways","MediaNode::InPointMediaTimeAsTicks",
            "MediaNode::InterlaceConsecutiveFrames","MediaNode::NodeContentType","MediaNode::OutPointMediaTimeAsTicks",
            "MediaNode::RemoveFlicker","MediaNode::SequenceColorSpace","MediaNode::SequenceColorSpaceID",
            "MediaNode::SequenceFieldType","MediaNode::SequenceFrameRate","MediaNode::SequenceHeight",
            "MediaNode::SequencePixelAspectRatioDen","MediaNode::SequencePixelAspectRatioNum","MediaNode::SequenceWidth",
            "MediaNode::StreamColorSpace","MediaNode::StreamColorSpaceID","MediaNode::StreamFieldType",
            "MediaNode::StreamFrameBlend","MediaNode::StreamFrameHeight","MediaNode::StreamFrameRate",
            "MediaNode::StreamFrameWidth","MediaNode::StreamPixelAspectRatioDen","MediaNode::StreamPixelAspectRatioNum",
            "MediaNode::StreamRemovePulldown","MediaNode::StreamReverseFieldDominance",
            "MediaNode::StreamTimeInterpolationType","MediaNode::TrackItemIsMuted"};
        if(!p.neutral({"MediaNode::ClipBackwards","MediaNode::ClipScaleToFramePolicy","MediaNode::DeinterlaceAlways",
            "MediaNode::InterlaceConsecutiveFrames","MediaNode::RemoveFlicker","MediaNode::SequenceFieldType",
            "MediaNode::StreamFieldType","MediaNode::StreamFrameBlend","MediaNode::StreamRemovePulldown",
            "MediaNode::StreamReverseFieldDominance","MediaNode::StreamTimeInterpolationType","MediaNode::TrackItemIsMuted"}) ||
            p.get("MediaNode::ClipSpeed")!="1" || p.number("MediaNode::SequenceWidth")!=width ||
            p.number("MediaNode::SequenceHeight")!=height || p.number("MediaNode::StreamFrameWidth")!=width ||
            p.number("MediaNode::StreamFrameHeight")!=height || p.number("MediaNode::SequenceFrameRate")!=step ||
            p.number("MediaNode::StreamFrameRate")!=step || p.number("MediaNode::SequencePixelAspectRatioDen")!=1 ||
            p.number("MediaNode::SequencePixelAspectRatioNum")!=1 || p.number("MediaNode::StreamPixelAspectRatioDen")!=1 ||
            p.number("MediaNode::StreamPixelAspectRatioNum")!=1)return reason("source or sequence transform");
        if(wrapper){
            if(!p.allowed(shared,{"MediaNode::NestedSequenceHash","MediaNode::SelectedMulticamTrackTimelineID",
                "MediaNode::SequenceAutoInverseGamutMappingEnabled","MediaNode::SequenceColorAwareEffectsEnabled",
                "MediaNode::SequenceColorManagementSystem","MediaNode::SequenceGraphicsWhiteLuminance",
                "MediaNode::SequenceOutputColorSpaceID","MediaNode::SequenceOutputGamutMapControls"}) ||
               !p.neutral({"MediaNode::SequenceAutoInverseGamutMappingEnabled","MediaNode::SequenceColorAwareEffectsEnabled",
                 "MediaNode::SequenceColorManagementSystem","MediaNode::InPointMediaTimeAsTicks"}) ||
               p.number("MediaNode::OutPointMediaTimeAsTicks")!=end || p.number("MediaNode::NodeContentType")!=1 ||
               p.get("MediaNode::NestedSequenceHash").size()!=36 || p.get("MediaNode::SequenceColorSpaceID").empty() ||
               p.get("MediaNode::StreamColorSpaceID")!=p.get("MediaNode::SequenceColorSpaceID"))return reason("nested sequence settings");
            auto id=p.number("MediaNode::SelectedMulticamTrackTimelineID");
            if(id<=0 || id>INT32_MAX)return reason("missing nested timeline");
            inner=PrTimelineID(id);
            return true;
        }
        if(!p.allowed(shared,{"MediaNode::AnalyzerCacheMediaPath","MediaNode::AnalyzerContentState","MediaNode::ClipID",
             "MediaNode::ImplementationID","MediaNode::MediaDuration","MediaNode::MediaInstanceString","MediaNode::MediaIsDraft",
             "MediaNode::MediaIsOffline","MediaNode::MediaIsPending","MediaNode::MediaModState","MediaNode::MediaOfflineReason",
             "MediaNode::MediaStreamGroup","MediaNode::OrientationType","MediaNode::PreserveRGB","MediaNode::StartTimecodeOffset",
             "MediaNode::StreamAlphaType","MediaNode::StreamFrameVidSubType","MediaNode::StreamIgnoreAlpha",
             "MediaNode::StreamInvertAlpha","MediaNode::StreamIsRollCrawl","MediaNode::kVideoSegmentProperty_Media_StreamIsContinuousTime"}) ||
           !p.neutral({"MediaNode::MediaIsDraft","MediaNode::MediaIsOffline","MediaNode::MediaIsPending","MediaNode::MediaOfflineReason",
              "MediaNode::MediaStreamGroup","MediaNode::NodeContentType","MediaNode::OrientationType","MediaNode::PreserveRGB",
              "MediaNode::StartTimecodeOffset","MediaNode::StreamInvertAlpha","MediaNode::StreamIsRollCrawl"}) ||
           p.get("MediaNode::kVideoSegmentProperty_Media_StreamIsContinuousTime")!="false" || p.number("MediaNode::StreamIgnoreAlpha")!=1 ||
           p.number("MediaNode::StreamFrameVidSubType")!=0x61766331)return reason("unsupported source metadata");
        auto id=p.number("MediaNode::ClipID"),total=p.number("MediaNode::MediaDuration");
        if(id<1 || id>INT32_MAX || total<1)return reason("invalid clip identity");
        clip=id;length=total;
        return true;
    }
    bool path(csSDK_int32 master,PrTime a,PrTime z,PrTime delta,bool wrapper){
        Node top(api),item(api),leaf(api);
        PrTime actual=0;
        top.live=!api->AcquireNodeForTime(master,a,&top.id,&actual);
        if(!top.live || actual!=delta)return reason("ambiguous timeline start");
        if(!top.plain(0,wrapper,delta,z-a,step) || !top.child(item) ||
           !item.plain(1,wrapper,delta,z-a,step) || !item.child(leaf) ||
           !leaf.plain(2,wrapper,delta,z-a,step))return reason("unsupported effect, blend, rate, or layer");
        Properties compositor,edit,media;
        if(!compositor.read(api,top.id) || !compositor.values.empty() ||
           !edit.read(api,item.id) || !media.read(api,leaf.id))return reason("missing node information");
        constexpr auto working=R"({"baseColorProfile":{"colorProfileName":"BT.709 RGB Full"},"baseProfileType":1})";
        constexpr auto display=R"({"baseColorProfile":{"colorProfileName":"BT.709,32f,Display-Referred"},"baseProfileType":1})";
        constexpr auto neutral=R"({"version":3})";
        if(edit.get("ClipNode::GamutMapControls")!=(wrapper?neutral:R"({"version":2})") ||
           media.get("MediaNode::SequenceColorSpace")!=working ||
           media.get("MediaNode::StreamColorSpace")!=(wrapper?working:display) ||
           (wrapper && (media.get("MediaNode::SequenceOutputGamutMapControls")!=neutral ||
                        media.number("MediaNode::SequenceGraphicsWhiteLuminance")!=100)))
            return reason("unrecognized color pipeline");
        if(!clipProperties(edit,wrapper))return reason("clip transform");
        if(!mediaProperties(media,wrapper))return false;
        if(wrapper)return true;
        auto cursor=items.empty()?0:items.back().sequenceOut;
        auto frames=be_stream_span(step,cursor,end,a,z,delta,length);
        if(benc_last_trap_code() || frames<1)return reason("gap, partial edit or invalid timing");
        const auto& file=media.get("MediaNode::MediaInstanceString");
        if(file.empty() || file.front()!='/')return reason("source path");
        // A given importer ID must always mean the same file and duration.
        // Reject aliases and multiple interpretations of a single file.
        for(const auto& x:items){
            if((x.nativeClip==clip)!=(x.file==file) ||
               (x.nativeClip==clip && x.nativeDuration!=length))return reason("ambiguous clip identity");
        }
        items.push_back({a,z,delta,a,z,delta,delta+(z-a),file,csSDK_int32(clip),length});
        return true;
    }
    bool inspect(PrTimelineID timeline,csSDK_int32 id,PrSDKColorSpaceID target){
        if(!api->GetSegmentCount || !api->GetSegmentInfo || !api->AcquireNodeForTime || !api->ReleaseVideoNodeID ||
           !api->GetNodeInfo || !api->GetNodeInputCount || !api->GetNodeOperatorCount || !api->AcquireInputNodeID ||
           !api->TransformNodeTime || !api->GetNodeTimeScale || !api->GetVideoSegmentsPropertiesExt ||
           !api->IterateNodeProperties)return reason("incomplete sequence services");
        if(step<=0 || end<=0 || !rec709(target,false) || !sameTimeline(timeline))return reason("color or geometry");
        csSDK_int32 size=0;
        PrTime a=0,z=0,delta=0;
        prPluginID hash{};
        if(api->GetSegmentCount(id,&size) || size!=1 || api->GetSegmentInfo(id,0,&a,&z,&delta,&hash) ||
           a!=0 || z!=end || delta!=0 || !path(id,a,z,delta,true) || !inner || inner==timeline)
            return reason("missing neutral export wrapper");
        csSDK_int32 key=0;
        if(api->AcquireVideoSegmentsID(inner,&key))return reason("inner timeline unavailable");
        struct Owner{
            const PrSDKVideoSegmentSuite* s;csSDK_int32 id;
            ~Owner(){s->ReleaseVideoSegmentsID(id);}
        } owner{api,key};
        if(!sameTimeline(inner) || api->GetSegmentCount(key,&size) || size<1 || size>256)
            return reason("unsupported inner sequence");
        PrTime next=0;
        for(int i=0;i<size;i++){
            if(api->GetSegmentInfo(key,i,&a,&z,&delta,&hash) || a!=next || z<=a || z>end ||
               !path(key,a,z,delta,false))return reason("unsupported segment");
            next=z;
        }
        if(next!=end)return reason("incomplete picture track");
        if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Verified %zu neutral source spans.\n",items.size());
        return true;
    }
};
} // cuts
} // blood
