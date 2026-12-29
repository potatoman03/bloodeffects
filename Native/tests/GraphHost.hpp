// A transparent export wrapper and two cuts in a single child timeline.
// Change one characteristic per negative test and require no output.
PrSDKColorManagementSuite graphColors{};
const PrSDKColorSpaceID rgbToken={{123,456}};
std::string secondSource;
PrSDKClipRenderSuite clipHost{};
PPixHand rawImage=nullptr;
std::vector<uint8_t> rawY,rawUV;
int graphFault=0,nodeRefs=0;
void configureGraph(){
    graphCase=true;
    shift=0;
    clipHost.FindFrame=[](PrClipID key,const PrTime* at,ClipFrameFormat* formats,csSDK_int32 n,bool sync,PPixHand* picture){
        constexpr int want[]={60,90,119,0,30,59};
        assert(key==(!secondSource.empty() && delivered>3?78:77) && !rawImage && delivered>0 && *at==step*want[delivered-1]);
        assert(n==1 && sync && formats->inPixelFormat==nv12 && formats->inWidth==w && formats->inHeight==h);
        if(graphFault==27)return 1;
        if(graphFault==28)return 0;
        rawY=yPlane;rawUV.resize((w+8)*h/2);
        for(int i=0;i<h/2;i++)for(int j=0;j<w/2;j++){
            rawUV[i*(w+8)+2*j]=cbPlane[i*(w/2+4)+j];
            rawUV[i*(w+8)+2*j+1]=crPlane[i*(w/2+8)+j];
        }
        if(graphFault==29)cbPlane[2]^=1;
        if(graphFault==30)for(auto& v:yPlane)v^=1;
        if(graphFault==31)rawUV[3]^=1;
        *picture=rawImage=reinterpret_cast<PPixHand>(rawY.data());return 0;
    };
    graphColors.GetColorSpaceTypeForColorSpace=[](const PrSDKColorSpaceID*,PrSDKColorSpaceType* type){
        *type=kPrSDKColorSpaceType_SEITags;return 0;
    };
    graphColors.GetSEIColorCodesForColorSpace=[](const PrSDKColorSpaceID* id,prSEIColorCodesRec* tags){
        bool rgb=memcmp(id,&rgbToken,sizeof(*id))==0;
        *tags=prSEIColorCodesRec(graphFault==1?9:1,1,rgb?0:1,rgb?32:8,rgb,rgb,false);return 0;
    };
    smart.BuildColorManagedSmartRenderSegmentListNoPreviewFiles=[](SegmentInfoCallback,void*,csSDK_int32,PrTime,PrPixelFormat,PrSDKColorSpaceID){return 0;};
    segments.GetVideoSegmentsPropertiesExt=[](PrTimelineID t,prRect* box,csSDK_int32* x,csSDK_int32* y,PrTime* duration,prFieldType* field,PrSDKColorSpaceID* color){
        *x=*y=1;*duration=step;*field=prFieldsNone;*color=rgbToken;
        box->right=w-(t==66 && graphFault==2);box->bottom=h;return 0;
    };
    segments.AcquireVideoSegmentsID=[](PrTimelineID tid,csSDK_int32* key){
        assert(tid==0 || tid==66);++acquired;*key=tid==66?16:15;return 0;
    };
    segments.ReleaseVideoSegmentsID=[](csSDK_int32 key){assert(acquired==key-14);--acquired;return 0;};
    segments.GetSegmentCount=[](csSDK_int32 key,csSDK_int32* out){*out=key==15?1:2;return 0;};
    segments.GetSegmentInfo=[](csSDK_int32 key,csSDK_int32 number,PrTime* first,PrTime* end,PrTime* offset,prPluginID*){
        int n=key==15?120:60;
        *first=step*n*number;*end=step*n*(number+1);*offset=key==15?0:step*n*(1-number);
        if(number && graphFault==3)(*first)++;
        if(number && graphFault==4)(*offset)++;
        return 0;
    };
    segments.AcquireNodeForTime=[](csSDK_int32 key,PrTime when,csSDK_int32* id,PrTime* offset){
        *id=key==15?100:when?300:200;
        *offset=*id==200?60*step:0;
        if(graphFault==4 && *id==300)++*offset;
        ++nodeRefs;return 0;
    };
    segments.ReleaseVideoNodeID=[](csSDK_int32 n){assert(n>=100 && n<=302 && nodeRefs>0);nodeRefs--;return 0;};
    segments.GetNodeInfo=[](csSDK_int32 id,char* name,prPluginID*,csSDK_int32* flags){
        const char* names[]={kVideoSegment_NodeType_Compositor,kVideoSegment_NodeType_Clip,kVideoSegment_NodeType_Media};
        strcpy(name,graphFault==5 && id==201?kVideoSegment_NodeType_Effect:names[id%100]);
        *flags=id<200?84:85;
        if(id==302 && graphFault==6)*flags|=128;
        return 0;
    };
    segments.GetNodeInputCount=[](csSDK_int32 n,csSDK_int32* out){*out=(n%100==2?0:1)+(graphFault==7 && n==200);return 0;};
    segments.GetNodeOperatorCount=[](csSDK_int32 n,csSDK_int32* out){*out=graphFault==8 && n==201;return 0;};
    segments.AcquireInputNodeID=[](csSDK_int32 id,csSDK_int32 k,PrTime* offset,csSDK_int32* child){
        assert(!k);*child=id+1;*offset=graphFault==9 && id==201;nodeRefs++;return 0;
    };
    segments.TransformNodeTime=[](csSDK_int32 id,PrTime input,PrTime* result){*result=input+(graphFault==10 && id==301);return 0;};
    segments.GetNodeTimeScale=[](csSDK_int32 id,PrTime,double* rate){*rate=graphFault==11 && id==201?.75:1;return 0;};
    segments.IterateNodeProperties=[](csSDK_int32 id,SegmentNodePropertyCallback cb,csSDK_int32 token){
        std::map<std::string,std::string> props;
        bool wrap=id<200;
        auto t=std::to_string(step);
        auto length=std::to_string(step*120);
        if(id%100==1){
            props={{"ClipNode::ClipBackwards","0"},{"ClipNode::ClipSpeed","1"},{"ClipNode::TrackID","1"},
                {"ClipNode::TrackItemStartAsTicks","0"},{"ClipNode::TrackItemEndAsTicks",length},
                {"ClipNode::EffectiveTrackItemStartAsTicks","0"},{"ClipNode::EffectiveTrackItemEndAsTicks",length},
                {"ClipNode::UntrimmedDuration",length}};
            props["ClipNode::GamutMapControls"]=wrap?R"({"version":3})":R"({"version":2})";
            if(graphFault==24 && !wrap)props["ClipNode::GamutMapControls"]="modified";
            if(graphFault==12 && !wrap)props["ClipNode::TimeRemapping"]="test";
            if(graphFault==13 && wrap)props["ClipNode::ClipSpeed"]="2";
        }
        if(id%100==2){
            for(const char* key:{"ClipBackwards","ClipScaleToFramePolicy","DeinterlaceAlways","InterlaceConsecutiveFrames",
                "RemoveFlicker","SequenceFieldType","StreamFieldType","StreamFrameBlend","StreamRemovePulldown",
                "StreamReverseFieldDominance","StreamTimeInterpolationType","TrackItemIsMuted"})
                props[std::string("MediaNode::")+key]="0";
            for(const char* key:{"ClipSpeed","StreamPixelAspectRatioDen","StreamPixelAspectRatioNum",
                "SequencePixelAspectRatioDen","SequencePixelAspectRatioNum"})props[std::string("MediaNode::")+key]="1";
            props["MediaNode::StreamFrameWidth"]=props["MediaNode::SequenceWidth"]=std::to_string(w);
            props["MediaNode::StreamFrameHeight"]=props["MediaNode::SequenceHeight"]=std::to_string(h);
            props["MediaNode::SequenceFrameRate"]=props["MediaNode::StreamFrameRate"]=t;
            props["MediaNode::StreamColorSpaceID"]=props["MediaNode::SequenceColorSpaceID"]="709";
            props["MediaNode::InPointMediaTimeAsTicks"]="0";
            props["MediaNode::OutPointMediaTimeAsTicks"]=length;
            props["MediaNode::NodeContentType"]=wrap?"1":"0";
            props["MediaNode::SequenceColorSpace"]=R"({"baseColorProfile":{"colorProfileName":"BT.709 RGB Full"},"baseProfileType":1})";
            props["MediaNode::StreamColorSpace"]=wrap?props["MediaNode::SequenceColorSpace"]:
                R"({"baseColorProfile":{"colorProfileName":"BT.709,32f,Display-Referred"},"baseProfileType":1})";
            if(graphFault==25)props["MediaNode::StreamColorSpace"]="unknown";
            if(wrap){
                props["MediaNode::SequenceOutputGamutMapControls"]=R"({"version":3})";
                props["MediaNode::SequenceGraphicsWhiteLuminance"]="100";
                if(graphFault==26)props["MediaNode::SequenceOutputGamutMapControls"]="tonemap";
                props["MediaNode::NestedSequenceHash"]="10000000-2345-6789-1234-123456789012";
                props["MediaNode::SelectedMulticamTrackTimelineID"]="66";
                props["MediaNode::SequenceAutoInverseGamutMappingEnabled"]="0";
                props["MediaNode::SequenceColorAwareEffectsEnabled"]="0";
                props["MediaNode::SequenceColorManagementSystem"]="0";
                if(graphFault==14)props["MediaNode::SelectedMulticamTrack"]="1";
            }else{
                for(auto key:{"MediaIsDraft","MediaIsOffline","MediaIsPending","MediaOfflineReason","MediaStreamGroup",
                    "OrientationType","PreserveRGB","StartTimecodeOffset","StreamInvertAlpha","StreamIsRollCrawl"})
                    props[std::string("MediaNode::")+key]="0";
                props["MediaNode::kVideoSegmentProperty_Media_StreamIsContinuousTime"]="false";
                props["MediaNode::StreamIgnoreAlpha"]="1";
                props["MediaNode::StreamFrameVidSubType"]="1635148593";
                props["MediaNode::ClipID"]="77";
                props["MediaNode::MediaDuration"]=length;
                props["MediaNode::MediaInstanceString"]=source;
                if(!secondSource.empty() && id==302){
                    props["MediaNode::MediaInstanceString"]=secondSource;
                    if(graphFault!=32)props["MediaNode::ClipID"]="78";
                }
                if(graphFault==15)props["MediaNode::ProxyClipID"]="99";
                if(graphFault==16)props["MediaNode::StreamInputLUTID"]="example";
                if(graphFault==17)props["MediaNode::OrientationType"]="2";
                if(graphFault==18 && id==302)props["MediaNode::ClipID"]="78";
                if(graphFault==19)props["MediaNode::MediaDuration"]=std::to_string(step*119);
                if(graphFault==20)props["MediaNode::StreamFrameRate"]="0";
                if(graphFault==21)props["MediaNode::MediaIsOffline"]="1";
                if(graphFault==22)props["MediaNode::MediaInstanceString"]="offline";
                if(graphFault==23)props["MediaNode::UnknownTransform"]="1";
            }
        }
        for(auto& it:props)if(cb(token,it.first.c_str(),reinterpret_cast<const prUTF8Char*>(it.second.c_str())))return 1;
        return 0;
    };
}
