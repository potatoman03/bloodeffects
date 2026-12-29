// File > Scripts > Run Script File. Keep the adjoining bin folder in place.
// BLOOD_TEST is used only by the noninteractive verification harness.
(function () {
    function need(ok, why) { if (!ok) throw new Error(why); }
    function quote(s) { return "'"+String(s).replace(/'/g, "'\\''")+"'"; }
    function frame(sec, fps) {
        var f=sec*fps;
        need(Math.abs(Math.round(f)-f)<0.0001,"A cut does not land on a frame.");
        return Math.round(f);
    }
    function fixed(prop, expected) {
        if (!prop) return;
        need(!prop.expressionEnabled && !prop.isTimeVarying,"Animation or expressions need Adobe.");
        var v=prop.value;
        if (typeof expected=="number") need(Math.abs(v-expected)<0.0001,"Non-default "+prop.name);
        else for (var i=0;i<expected.length;i++) need(Math.abs(v[i]-expected[i])<0.0001,"Non-default "+prop.name);
    }
    function selection(c,start,duration) {
        need(c && c instanceof CompItem,"Select a composition with footage.");
        need(typeof start=="number" && typeof duration=="number" && isFinite(start) && isFinite(duration),
             "Choose a valid export range.");
        var a=frame(start,c.frameRate),b=frame(start+duration,c.frameRate);
        var end=frame(c.duration,c.frameRate);
        need(a>=0 && b>a && b<=end,"Choose a nonempty frame range inside the composition.");
        return {first:a,last:b};
    }
    function read(c) {
        need(c && c instanceof CompItem && c.numLayers, "Select a composition with footage.");
        need(!c.motionBlur && !c.frameBlending && !c.hideShyLayers && c.pixelAspect==1, "Use an unmodified, square-pixel composition.");
        need((!app.project.workingSpace || app.project.workingSpace=="Rec.709 Gamma 2.4") && !app.project.linearizeWorkingSpace, "Unsupported working space. Use the Adobe render queue.");
        var range=arguments.length>1?arguments[1]:null;
        if(range)need(typeof BLOOD_FRESH_VIDEO!="undefined" && BLOOD_FRESH_VIDEO===true,
                      "Choose Fresh H.264 to export a range.");
        else need(c.workAreaStart===0 && Math.abs(c.workAreaDuration-c.duration)<0.00001,
                  "Set the work area to the entire composition.");
        need(c.numLayers<=2000,"This composition has too many layers for direct export.");
        var fps=c.frameRate, clips=[], original=null, total=frame(c.duration,c.frameRate);
        var lo=range?range.first:0,hi=range?range.last:total;
        need(lo>=0 && lo<hi && hi<=total && Math.floor(lo)==lo && Math.floor(hi)==hi,
             "The selected range is outside the composition.");
        var boundaries=[lo,hi];
        for(var i=1;i<=c.numLayers;i++){
            var l=c.layer(i), s=l.source;
            need(l instanceof AVLayer && s instanceof FootageItem && s.file && s.file.exists && !s.useProxy &&
                 !s.footageMissing && !s.mainSource.isStill, "Every layer must be an online movie.");
            need(l.enabled && !l.solo && !l.parent && !l.adjustmentLayer && !l.threeDLayer && !l.guideLayer &&
                 !l.timeRemapEnabled && !l.hasTrackMatte && !l.isTrackMatte && !l.collapseTransformation &&
                 l.blendingMode==BlendingMode.NORMAL && l.stretch==100, "Layer mode, timing, mattes or parenting require Adobe.");
            need(!l.property("ADBE Effect Parade").numProperties && !l.property("ADBE Mask Parade").numProperties,
                 "Effects and masks require Adobe.");
            var styles=l.property("ADBE Layer Styles");
            if(styles)for(var z=1;z<=styles.numProperties;z++){
                var entry=styles.property(z);
                if (entry.enabled && !entry.matchName.match(/blendOptions/i))
                    throw Error("Layer styles require Adobe.");
            }
            need(s.width==c.width && s.height==c.height && s.pixelAspect==1 && Math.abs(s.frameRate-fps)<0.0001 &&
                 Math.abs(s.mainSource.nativeFrameRate-fps)<0.0001 && s.mainSource.loop==1 && !s.mainSource.hasAlpha,
                 "Scaling, retiming, looping or alpha require Adobe.");
            if (s.hasAudio) fixed(l.property("ADBE Audio Group").property("ADBE Audio Levels"),[0,0]);
            var tr=l.property("ADBE Transform Group");
            var pos=tr.property("ADBE Position");
            need(!pos.dimensionsSeparated,"Separated position dimensions require Adobe.");
            fixed(pos,[s.width/2,s.height/2]);
            fixed(tr.property("ADBE Anchor Point"),[s.width/2,s.height/2]);
            var scale=tr.property("ADBE Scale");
            var mirror=scale.value[0]<0, vertical=scale.value[1]<0;
            fixed(scale,[mirror?-100:100,vertical?-100:100]);
            var rotation=tr.property("ADBE Rotate Z");
            var steps=rotation ? Math.round(rotation.value/180) : 0;
            fixed(rotation,steps*180);
            if(Math.abs(steps%2)==1){mirror=!mirror;vertical=!vertical;}
            need(!vertical || (typeof BLOOD_FRESH_VIDEO!="undefined" && BLOOD_FRESH_VIDEO===true),
                 "Use Fresh H.264 for vertical flips and 180-degree rotation.");
            var transform=vertical?(mirror?"rotate180":"vflip"):(mirror?"mirror":"");
            fixed(tr.property("ADBE Opacity"),100);
            if(original===null) original=s.file.fsName;
            var first=frame(l.inPoint,fps), last=frame(l.outPoint,fps);
            need(first>=0 && first<last && last<=total,"Trim each layer to the composition.");
            clips.push({file:s.file.fsName,a:first,b:last,transform:transform,
                        start:frame(l.inPoint-l.startTime,fps),
                        sound:s.hasAudio, audible:s.hasAudio && l.audioEnabled,
                        duration:s.duration});
            // Keep source offsets relative to the original layer, including
            // layers that start before this range. Clip only event boundaries.
            if(first<hi && last>lo)boundaries.push(Math.max(first,lo),Math.min(last,hi));
        }
        // AE numbers the top layer first. Between event points a fully opaque
        // layer with a fixed transform covers every pixel. Sound is validated
        // independently, including silent overlays of the very same footage.
        boundaries.sort(function(x,y){return x-y;});
        var ranges=[], parts=[], changes=[], sameMaster=true;
        for(var k=1;k<boundaries.length;k++){
            var a=boundaries[k-1],b=boundaries[k];
            if(a==b)continue;
            var video=null,audio=null;
            for(var j=0;j<clips.length;j++){
                var active=clips[j];
                if(active.a>a || active.b<b)continue;
                if(!video)video=active;
                if(active.audible){
                    need(!audio,"Multiple simultaneous audio layers require Adobe.");
                    audio=active;
                }
            }
            need(video,"A gap in the picture needs the Adobe renderer.");
            need(video.sound ? (audio && audio.file==video.file && audio.start-audio.a==video.start-video.a) : !audio,
                 "The audible track must follow the visible footage at normal speed.");
            var start=video.start+a-video.a,end=start+b-a;
            need(start>=0,"Negative source time.");
            var spec=start+":"+end+(video.transform?":"+video.transform:"");
            if(video.transform)changes.push(a+":"+b+":"+video.transform);
            if(video.file!=original || start!=a || !video.duration || Math.abs(video.duration*fps-total)>0.001)
                sameMaster=false;
            ranges.push(spec);
            if(!parts.length || parts[parts.length-1].file!=video.file) parts.push({file:video.file,spans:[]});
            parts[parts.length-1].spans.push(spec);
        }
        need(parts.length,"No visible clips.");
        return {source:parts[0].file,ranges:ranges.join(","),frames:hi-lo,parts:parts,
                changes:changes,nativeRevision:sameMaster && changes.length>0};
    }
    function settings(){
        var c=current;
        need(c && c instanceof CompItem && c.numLayers,"Select a composition with footage.");
        var full=selection(c,0,c.duration);
        var area=selection(c,c.workAreaStart,c.workAreaDuration);
        var marked=area.first>0 || area.last<full.last;
        if(test)return {profile:test.profile||"parallel192",mbps:String(test.mbps||15),
                         range:marked && !test.full?area:full};
        var dialog=new Window("dialog","Fresh H.264");
        dialog.orientation="column";
        dialog.alignChildren="fill";
        var tip=dialog.add("statictext",undefined,
            "Encode from the original clips. Use simple cuts, flips or fixed 180° rotations.",
            {multiline:true});
        tip.preferredSize=[398,36];
        var scope=null;
        if(marked){
            var which=dialog.add("group");
            which.add("statictext",undefined,"Export");
            scope=which.add("dropdownlist",undefined,[
                "Work area · frames "+area.first+"–"+(area.last-1)+" ("+(area.last-area.first)+")",
                "Entire composition · "+full.last+" frames"]);
            scope.selection=0;
        }
        var pick=dialog.add("dropdownlist",undefined,[
            "Match After Effects · 8 bpc","Parallel · CPU and Apple hardware","CPU · Hardware decoding","Main · Apple hardware"]);
        pick.selection=0;
        var details=dialog.add("statictext",undefined,
            "Match uses progressive 8-bit Rec.709 H.264 or HEVC. Enter the Adobe target bitrate. Choose Parallel for faster exports.",
            {multiline:true});
        details.preferredSize=[398,42];
        var row=dialog.add("group");
        row.add("statictext",undefined,"Video");
        var target=row.add("edittext",undefined,"15");
        target.characters=5;
        row.add("statictext",undefined,"Mbps");
        var sound=row.add("dropdownlist",undefined,["AAC 192 kbps","AAC 320 kbps"]);
        sound.selection=0;
        sound.enabled=false;
        pick.onChange=function(){
            sound.enabled=pick.selection.index!=0;
            if(!sound.enabled)sound.selection=0;
        };
        var actions=dialog.add("group");
        actions.alignment="right";
        actions.add("button",undefined,"Cancel",{name:"cancel"});
        actions.add("button",undefined,"Continue",{name:"ok"});
        if(dialog.show()!=1)return null;
        return {profile:pick.selection.index==0?"ae192":["parallel","cpu","main"][pick.selection.index-1]+(sound.selection.index?"320":"192"),
                mbps:target.text,range:scope && scope.selection.index===0?area:full};
    }
    function command(program,job,out,smart,mbps){
        var mode=fresh ? "h264" : (smart ? "smart" : "cut");
        var args=[quote(program.fsName)];
        if(previous){
            args.push("recut",quote(job.source),quote(previous),quote(out.fsName),quote(job.ranges));
        } else if(job.nativeRevision){
            args.push(quote(job.source),quote(out.fsName),mbps);
            for(var n=0;n<job.changes.length;n++)args.push(quote(job.changes[n]));
        } else
        if (job.parts.length==1){
            args.push(mode,quote(job.source),quote(out.fsName));
            if(smart || fresh)args.push(mbps);
            args.push(quote(job.ranges));
            if(fresh)args.push(fresh.profile);
            if(local && !smart)args.push("local");
        } else {
            args.push("assemble",fresh?mode+"+"+fresh.profile:mode,quote(out.fsName),(smart||fresh)?mbps:"0");
            for(var i=0;i<job.parts.length;i++){
                args.push(quote(job.parts[i].file),quote(job.parts[i].spans.join(",")));
            }
        }
        if(fresh)args.unshift("BLOOD_UNCACHED_IO=1");
        args.push("2>&1");
        var result=args.join(" ");
        need(result.length<48000,"This edit has too many source switches for a single command.");
        return result;
    }
    var fresh=null;
    var local=typeof BLOOD_LOCAL_REORDER!="undefined" && BLOOD_LOCAL_REORDER===true;
    var previous=typeof BLOOD_REUSE_MOVIE=="string" ? BLOOD_REUSE_MOVIE : null;
    var test=typeof BLOOD_TEST!="undefined" ? BLOOD_TEST : null;
    try {
        var current=test ? app.project.renderQueue.item(1).comp : app.project.activeItem;
        if(typeof BLOOD_FRESH_VIDEO!="undefined" && BLOOD_FRESH_VIDEO===true){
            need(!previous && !local,"Finish the other Blood export first.");
            fresh=settings();
            if(!fresh)return;
            if(fresh.profile=="ae192")need(app.project.bitsPerChannel==8,
                "Match After Effects requires an 8 bpc project. Use the render queue for higher bit depths.");
            need(fresh.profile=="ae192" || /^(parallel|cpu|main)(192|320)$/.test(fresh.profile),"Unsupported H.264 option.");
            need(/^[1-9][0-9]{0,2}$/.test(fresh.mbps) && Number(fresh.mbps)<=500,"Enter 1 to 500 Mbps.");
        }
        var job=read(current,fresh?fresh.range:null);
        if(fresh)job.nativeRevision=false;
        if(local)need(!previous && job.parts.length==1 && !job.changes.length,
            "Local Reorder needs one unmodified source. Choose Blood Export for other supported edits.");
        if(previous){
            need(job.parts.length==1,"An edit map covers a single source movie.");
            job.nativeRevision=false;
        }
        var here=new File($.fileName).parent.parent;
        var program=new File(here.fsName+(job.nativeRevision?"/bin/blood-revise":"/bin/blood-encoder"));
        need(program.exists,"Keep the script inside BloodEncoder/adobe.");
        var out=test ? new File(test.output) : File.saveDialog("Blood • Save a new MP4");
        if(!out)return;
        if(!/\.mp4$/.test(out.fsName))out=new File(out.fsName+".mp4");
        need(!out.exists,"Choose a new output filename.");
        var what=job.parts.length==1 ? job.source : job.parts.length+" source sections";
        var hasEffects=job.changes.length>0;
        var detail=hasEffects ?
            "Blood will render horizontal flips in the original YUV color space. Unchanged video is reused where possible. Other effects require Adobe." :
            "This preserves compatible camera video without color conversion. Stereo or mono AAC may need encoding at cuts. Use the Adobe render queue for compositing or color processing.";
        if(local)detail="For local playback on this Mac. A complete reorder of compatible H.264 footage can reuse the original storage on APFS. Other supported cuts use a regular MP4. Choose Blood Export for streaming or sharing.";
        if(previous)detail="This verifies the original and reuses the previous H.264 delivery. Its edit map must cover the new cuts. Changed pictures and off-grid audio may be encoded again.";
        if(fresh)detail="Frames "+fresh.range.first+" through "+(fresh.range.last-1)+
            " will be encoded at a target of "+fresh.mbps+
            " Mbps from the source media. The composition must contain only supported cuts, flips or 180-degree rotations. After Effects stays busy until the export completes.";
        if (!test && !confirm("Export "+job.frames+" frames from "+what+"?\n\n"+detail))return;
        var rate=fresh?fresh.mbps:"0";
        if(hasEffects && !previous && !fresh){
            rate=test ? (test.mbps||"24") : prompt("Target Mbps for changed pictures and dependent frames (1–250)","24");
            if(rate===null)return;
            need(/^[1-9][0-9]{0,2}$/.test(rate) && Number(rate)<=250,"Enter 1 to 250 Mbps.");
        }
        var cmd=command(program,job,out,hasEffects,rate);
        var t=new Date().getTime(), msg=system.callSystem(cmd);
        if(!fresh && !previous && !local && !hasEffects && !out.exists && /Cut needs an IDR/.test(msg) && !test){
            var mbps=prompt("A cut falls between keyframes. Smart Cut renders the leading pictures of compatible H.264 shots. Enter the target Mbps for changed pictures or cancel.","24");
            if(mbps===null)return;
            need(/^[1-9][0-9]{0,2}$/.test(mbps) && Number(mbps)<=500,"Enter 1 to 500 Mbps.");
            t=new Date().getTime();
            msg=system.callSystem(command(program,job,out,true,mbps));
        }
        var ms=new Date().getTime()-t;
        var ok=job.nativeRevision ? /"copied":/.test(msg) : /Completed [0-9]+ frames/.test(msg);
        need(out.exists && out.length && ok,msg || "Export did not complete.");
        var res=msg+"\n"+ms+" ms\n"+out.fsName;
        if(test)test.result=res;else alert(res);
    } catch(e) {
        var failure="Blood export stopped. "+e.toString()+"\nUse the Adobe render queue for unsupported compositions.";
        if(test)test.result=failure;else alert(failure);
    }
}());
