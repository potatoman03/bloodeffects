/* Launched in the private Media Encoder process only. No project edits.
   Run the linked sequence through the native Blood exporter. A second
   output in the same queue item can supply Adobe's stereo AAC. */
(function(p){
    if($.getenv("HOME")!==p.profile || $.getenv("CFFIXED_USER_HOME")!==p.profile ||
        $.getenv("BLOOD_RENDER_SESSION")!==p.token)return;
    var closed=false,stopping=false,handles=[],failed=false,last=-1,start=0;
    var api=app.getEncoderHost(),front=app.getFrontend();
    function line(text){
        var f=new File(p.events);
        f.encoding="UTF-8";
        if(f.open("a")){f.writeln(String(text));f.close();}
    }
    function end(message){
        if(closed)return;
        closed=true;
        line(message);
        app.quit();
    }
    function cancel(){
        if(stopping)return;
        stopping=true;
        if(api.isBatchRunning())api.stopBatch();
        else end("STOP");
    }
    function reports(){
        for(var j=0;j<handles.length;j++){
            var result=String(handles[j].getLogOutput());
            if(result.length>131072)throw Error("Unexpected encoder report.");
            line("REPORT "+result.replace(/[\r\n]/g," "));
        }
    }
    function add(format,preset,out){
        var h=front.addDLToBatch(p.input,format,preset,p.id,out);
        if(!h)throw Error("Cannot open the saved Premiere sequence.");
        handles.push(h);
        var missing=h.getMissingAssets(true,true);
        if(missing && missing.length)throw Error("Relink missing footage in Premiere and save the project.");
        h.addEventListener("onEncodeFinished",function(e){
            if(closed || String(e.result)==="Done!")return;
            failed=true;
            line("FAILED");
            if(!api.isBatchRunning()){
                try{reports();}catch(ignore){}
                end("STOP");
            }else cancel();
        },false);
    }
    try{
        if(!api || !front || api.isBatchRunning() || (new File(p.video)).exists ||
           (new File(p.sound)).exists || !(new File(p.input)).exists || !(new File(p.preset)).exists){
            end("ERROR The private encoder session is unavailable.");return;
        }
        line("OPEN");
        var ids=front.getDLItemsAtRoot(p.input),ok=false;
        for(var i=0;i<ids.length;i++)if(String(ids[i]).toLowerCase()===p.id)ok=true;
        if(!ok)throw Error("Choose a sequence at the top level of this Premiere project.");
        front.addEventListener("onBatchItemCreationFailed",function(){end("ERROR Premiere could not prepare this sequence.");},false);
        if(!p.audioOnly)add(p.format,p.preset,p.video);
        if(p.stereo)add("AAC Audio",p.aac,p.sound);
        api.addEventListener("onEncodingItemProgressUpdate",function(e){
            if(closed || stopping)return;
            if((new File(p.stop)).exists){cancel();return;}
            var n=Math.max(0,Math.min(99,Math.floor(Number(e.progress)*100)));
            if(n>last){last=n;line("PROGRESS "+n);}
        },false);
        api.addEventListener("onBatchEncoderStatusChanged",function(e){
            if(closed)return;
            var state=String(e.batchEncoderStatus);
            if(state!=="stopped")return;
            if(stopping || (new File(p.stop)).exists){
                if(failed){try{reports();}catch(ignore){}}
                end("STOP");return;
            }
            try{
                reports();
                if((!p.audioOnly && !(new File(p.video)).exists) || (p.stereo && !(new File(p.sound)).exists)){
                    end("ERROR No completed movie. Check the selected mode, source format and available space.");
                    return;
                }
                end("OK "+String(new Date().getTime()-start));
            }catch(err){end("ERROR The batch did not produce a readable report.");}
        },false);
        if((new File(p.stop)).exists){end("STOP");return;}
        start=new Date().getTime();
        line("START");
        if(!api.runBatch())throw Error("Media Encoder could not start the export.");
    }catch(e){end("ERROR "+String(e.message||e).replace(/[\r\n]/g," ").substr(0,400));}
})(__BLOOD_PATHS__);
