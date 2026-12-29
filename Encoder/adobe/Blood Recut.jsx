// Use a delivery created with "Save edit map" to render a new ordering.
// The main command still checks the composition and asks for a new output.
(function () {
    var folder = new File($.fileName).parent;
    var command = new File(folder.fsName + "/Blood Export.jsx");
    var test = typeof BLOOD_TEST != "undefined" ? BLOOD_TEST : null;
    if (!command.exists) {
        if (test) test.result = "Missing main command.";
        else alert("Keep Blood Recut.jsx next to Blood Export.jsx.");
        return;
    }
    var file = test ? new File(test.previous) :
        File.openDialog("Choose the previous H.264 movie with a saved Blood edit map");
    if (!file) return;
    try {
        $.global.BLOOD_REUSE_MOVIE = file.fsName;
        $.evalFile(command);
    } finally {
        delete $.global.BLOOD_REUSE_MOVIE;
    }
}());
