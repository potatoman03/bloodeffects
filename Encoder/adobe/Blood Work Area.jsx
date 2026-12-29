// The Work Area command changes one interval. Blood Marker Ranges selects
// multiple intervals for a single queue pass. The master supplies all sound.
(function () {
    var marked = typeof BLOOD_MARKED_RANGES != "undefined" && BLOOD_MARKED_RANGES === true;
    var jobs = [], queue = null, rendering = false, message = "";
    function check(ok, reason) { if (!ok) throw new Error(reason); }
    function quoted(x) { return "'" + String(x).replace(/'/g,"'\\''") + "'"; }
    function onGrid(time, step) {
        var value = time / step;
        check(isFinite(value) && Math.abs(value - Math.round(value)) < 0.001, "The edit must be frame aligned.");
        return Math.round(value);
    }
    function numberFrom(text, key) {
        var match = new RegExp('"' + key + '"\\s*:\\s*([0-9]+)').exec(text);
        check(match, "The encoder could not inspect the master.\n" + text);
        return parseInt(match[1],10);
    }
    function selectRanges(comp, length) {
        var list = [], markers = comp.markerProperty;
        function add(time, duration) {
            var a = onGrid(time,comp.frameDuration);
            var b = a + onGrid(duration,comp.frameDuration);
            check(a >= 0 && b > a && b <= length, "Each selected interval must have a positive duration inside the composition.");
            var prev = list.length ? list[list.length - 1] : null;
            if (prev && a <= prev.end) {
                check(a >= prev.first, "Check the marker order.");
                prev.end = Math.max(prev.end,b);
            } else {
                list.push({first:a,end:b});
            }
        }
        if (!marked) {
            add(comp.workAreaStart,comp.workAreaDuration);
        } else {
            check(markers && markers.numKeys, "Add composition markers with duration and the comment Blood.");
            for (var k=1; k<=markers.numKeys; k++) {
                var obj = markers.keyValue(k);
                if (/^\s*Blood\s*$/i.test(obj.comment)) add(markers.keyTime(k),obj.duration);
            }
            check(list.length, "No composition duration markers with the comment Blood were found.");
        }
        check(list.length <= 64, "Use at most 64 separate intervals per revision.");
        check(list.length != 1 || list[0].end - list[0].first < length,
              "Select only the frames that changed. Include effect tails and motion blur.");
        return list;
    }
    try {
        var comp = app.project && app.project.activeItem;
        check(comp && comp instanceof CompItem, "Select the composition that produced the master.");
        check(comp.pixelAspect === 1 && comp.displayStartTime === 0,
              "Use a square-pixel composition starting at zero.");
        queue = app.project.renderQueue;
        check(!queue.rendering, "Finish the active Adobe render first.");
        for (var n = 1; n <= queue.numItems; n++) {
            check(!queue.item(n).render, "Uncheck other queued items first. This script leaves their settings intact.");
        }
        var length = onGrid(comp.duration,comp.frameDuration);
        var ranges = selectRanges(comp, length);
        var count = 0, labels = [], z;
        for (z=0;z<ranges.length;z++) {
            count += ranges[z].end-ranges[z].first;
            if (z<10) labels.push(ranges[z].first + "–" + (ranges[z].end-1));
        }
        if (ranges.length>10) labels.push("and " + (ranges.length-10) + " more");
        var program = new File(new File($.fileName).parent.parent.fsName + "/bin/blood-revise");
        check(program.exists, "Keep this script in the adobe folder beside the bin folder.");
        var master = File.openDialog("Select the compatible H.264 master for this composition");
        if (!master) return;
        var info = system.callSystem(quoted(program.fsName) + " info " + quoted(master.fsName) + " 2>&1");
        check(/"tagged_709":true/.test(info),
              "Use a compatible, fully tagged Rec.709 H.264 master.\n" + info);
        check(numberFrom(info,"width") == comp.width && numberFrom(info,"height") == comp.height &&
              numberFrom(info,"frames") == length &&
              Math.abs(numberFrom(info,"fps_num") / numberFrom(info,"fps_den") - comp.frameRate) < 0.0001,
              "The master and composition must have the same size, duration and frame rate.");
        var output = File.saveDialog("Save the revised movie as a new MP4");
        if (!output) return;
        if (!/\.mp4$/.test(output.fsName)) output = new File(output.fsName + ".mp4");
        check(!output.exists, "Choose a new output filename.");
        var reordered = /"decode_lead":2/.test(info);
        var suggested = reordered ? numberFrom(info,"target_mbps") : 24;
        var rate = prompt("Target Mbps for the changed pictures and dependent frames (1–250)",String(suggested));
        if (rate === null) return;
        check(/^[1-9][0-9]{0,2}$/.test(rate) && Number(rate) <= 250, "Use an integer from 1 through 250.");
        if (reordered && Number(rate) != suggested) {
            var checkRate = system.callSystem(quoted(program.fsName) + " info " + quoted(master.fsName) + " " + rate + " 2>&1");
            check(/"tagged_709":true/.test(checkRate), "The selected bitrate does not match the master. Try " +
                  suggested + " Mbps.\n" + checkRate);
        }
        var detail = reordered ? "Blood will rebuild the surrounding frame groups at " + rate +
            " Mbps, including any earlier pictures that depend on the changes.\n" : marked ? "Eligible H.264 inserts keep their original bitrate. Other pictures that need encoding use " + rate + " Mbps.\n" : "";
        if (!confirm("Replace " + count + " pictures in " + ranges.length + " range(s)?\n" + labels.join(", ") +
            "\n\nAfter Effects will render the selected ranges at 40 Mbps. " + detail +
            "The new movie keeps all audio from the master. Changes outside the selection will be missing. " +
            "Use a full export for new audio, retiming, global changes or a different composition.")) return;

        // Create a distinct new output per range and use only the queue items
        // owned by this job. Leave existing disabled render items untouched.
        var started = (new Date()).getTime();
        var cmd = [quoted(program.fsName),quoted(master.fsName),quoted(output.fsName),rate];
        for (z=0;z<ranges.length;z++) {
            var start = ranges[z].first, stop = ranges[z].end;
            var temporary = new File(Folder.temp.fsName + "/BloodArea-" + started + "-" + z + "-" +
                                     Math.floor(Math.random() * 100000000) + ".mp4");
            check(!temporary.exists, "Temporary file already exists. Try again.");
            var item = queue.items.add(comp);
            jobs.push({file:temporary,item:item});
            var rTemplates = item.templates, best = null;
            for (var i=0; i<rTemplates.length; i++) {
                if (/^Best Settings$/i.test(rTemplates[i])) best = rTemplates[i];
            }
            check(best, "The English Best Settings render template is required.");
            item.applyTemplate(best);
            item.timeSpanStart = start * comp.frameDuration;
            item.timeSpanDuration = (stop-start) * comp.frameDuration;
            var templates = item.outputModule(1).templates, target = null;
            for (var j=0; j<templates.length; j++) {
                if (/^H\.264.*40 Mbps$/i.test(templates[j])) target = templates[j];
            }
            check(target, "The H.264 40 Mbps output template is missing.");
            item.outputModule(1).applyTemplate(target);
            item.outputModule(1).file = temporary;
            item.outputModule(1).postRenderAction = PostRenderAction.NONE;
            item.render = true;
            cmd.push(quoted(start + ":" + stop + (marked ? ":keep=" : ":file=") + temporary.fsName));
        }
        cmd.push("2>&1");
        check(cmd.join(" ").length < 48000, "The file paths are too long. Use fewer ranges.");
        for (z=0;z<jobs.length;z++) check(!jobs[z].file.exists, "A temporary destination is already in use.");
        rendering = true;
        queue.render();
        for (z=0;z<jobs.length;z++) {
            var job = jobs[z];
            check(job.item.status == RQItemStatus.DONE && job.file.exists && job.file.length > 0,
                  "An insert did not finish. No revised movie was created.");
        }
        var result = system.callSystem(cmd.join(" "));
        check(output.exists && output.length && /"copied":/.test(result),
              "The encoder rejected the replacement.\n" + result);
        var kept = /"insert_packets":/.test(result) ? numberFrom(result,"insert_packets") : 0;
        message = "Created " + output.fsName + "\n" + count + " changed pictures. " +
                  numberFrom(result,"copied") + " original pictures copied. " +
                  numberFrom(result,"dependency_tail") + " additional pictures encoded.\n" +
                  (marked && !reordered ? kept + " insert pictures kept without another encode.\n" : "") +
                  (((new Date()).getTime() - started)/1000).toFixed(2) + " seconds including the Adobe render.";
    } catch (e) {
        message = "Revision stopped. " + e.toString();
    } finally {
        if (jobs.length && queue && !queue.rendering) {
            for (var q=jobs.length-1;q>=0;q--) {
                var tmp = jobs[q].file;
                try { jobs[q].item.remove(); }
                catch (cleanup) { message += "\nRemove the temporary Blood render queue item manually."; }
                if (rendering && tmp.exists) {
                    try {
                        if (!tmp.remove()) message += "\nTemporary render remains at " + tmp.fsName;
                    } catch (error) { message += "\nTemporary render remains at " + tmp.fsName; }
                }
            }
        } else if (jobs.length) {
            message += "\nThe queue is still active. Check the temporary Blood items when it stops.";
        }
        if (message) alert(message);
    }
}());
