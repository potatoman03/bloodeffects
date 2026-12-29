// Force a full export without loading an earlier project delivery or edit map.
(function(){
    var file=new File(new File($.fileName).parent.fsName + "/Blood Export.jsx");
    var test=typeof BLOOD_TEST!="undefined"?BLOOD_TEST:null;
    if(!file.exists || typeof $.global.BLOOD_LOCAL_REORDER!="undefined" ||
       typeof $.global.BLOOD_REUSE_MOVIE!="undefined" || typeof $.global.BLOOD_FRESH_VIDEO!="undefined"){
        var error=file.exists?"Another Blood command is active.":"Keep Blood Fresh H.264.jsx next to Blood Export.jsx.";
        if(test)test.result=error;else alert(error);
        return;
    }
    try{
        $.global.BLOOD_FRESH_VIDEO=true;
        $.evalFile(file);
    }finally{
        delete $.global.BLOOD_FRESH_VIDEO;
    }
}());
