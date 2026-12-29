// Mark the intervals to replace with duration markers on the composition.
// A comment of "Blood" identifies each marker. Layer markers are ignored.
(function () {
    var folder = new File($.fileName).parent;
    var command = new File(folder.fsName + "/Blood Work Area.jsx");
    if (!command.exists) {
        alert("Keep Blood Marker Ranges.jsx beside Blood Work Area.jsx.");
        return;
    }
    if (typeof BLOOD_MARKED_RANGES != "undefined") {
        alert("A Blood marker job is already running.");
        return;
    }
    try {
        $.global.BLOOD_MARKED_RANGES = true;
        $.evalFile(command);
    } finally {
        delete $.global.BLOOD_MARKED_RANGES;
    }
}());
