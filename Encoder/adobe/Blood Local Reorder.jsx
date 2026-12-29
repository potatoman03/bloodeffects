// Optional fast layout for an unchanged complete rearrangement of one movie.
// All composition checks and output handling live in the main export command.
(function(){
    var file = new File(new File($.fileName).parent.fsName + "/Blood Export.jsx");
    var test = typeof BLOOD_TEST != "undefined" ? BLOOD_TEST : null;
    if(!file.exists || typeof $.global.BLOOD_LOCAL_REORDER != "undefined" ||
       typeof $.global.BLOOD_REUSE_MOVIE != "undefined"){
        var error = file.exists ? "Another Blood command is active." : "Keep Blood Local Reorder.jsx next to Blood Export.jsx.";
        if(test)test.result=error;else alert(error);
        return;
    }
    try{
        $.global.BLOOD_LOCAL_REORDER = true;
        $.evalFile(file);
    }finally{
        delete $.global.BLOOD_LOCAL_REORDER;
    }
}());
