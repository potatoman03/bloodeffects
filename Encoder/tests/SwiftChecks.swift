import Foundation

@main struct SwiftChecks {
    static func main() async throws {
        precondition(FrameReport("frames 17880 120 2 mp4")?.tail==2)
        precondition(FrameReport("frames 18000 0 0 clone")?.local==true)
        precondition(FrameReport("frames 195 45 15 patch")?.patch==true)
        for bad in ["frames 1 1 0 clone","frames 1 0 1 mp4","frames -1 3 0 mp4","frames 0 0 0 mp4","frames 100000000 1 0 mp4","frames 1 0 0 oops"]{
            precondition(FrameReport(bad)==nil)
        }
        precondition(WorkerFootprint.sample(0)==nil)
        precondition((WorkerFootprint.sample(ProcessInfo.processInfo.processIdentifier) ?? 0)>0)
        precondition(WorkerFootprint.caption(16*1024*1024).contains("16.0 MiB"))
        precondition(WorkerFootprint.caption(1024*1024*1024).contains("1.00 GiB"))
        let match = PremiereResult("Premiere result match signal 18000")
        precondition(match?.selected == .match && match?.frames == 18000 && match?.recovered == false)
        let fallback = PremiereResult("Premiere result render recovered 600")
        precondition(fallback?.selected == .render && fallback?.recovered == true)
        precondition(fallback?.summary(requested: .automatic, sound: .adobe).contains("Render with effects (automatic)") == true)
        precondition(PremiereResult("Premiere result fast silent 10")?.selected == .fast)
        precondition(PremiereResult("Premiere result unknown signal 1")?.frames == 1)
        for bad in ["Premiere result auto signal 60","Premiere result x signal 0","Premiere result fast recovered -1","Premiere result match no 60"] {
            precondition(PremiereResult(bad) == nil)
        }
        let args = CommandLine.arguments
        precondition(args.count == 5, "Pass bundled tools, 8 second master, project fixture and scratch directory.")
        let tools = URL(fileURLWithPath: args[1])
        let master = URL(fileURLWithPath: args[2])
        let project = URL(fileURLWithPath: args[3])
        let out = URL(fileURLWithPath: args[4])
        let rows = try await Worker.premiereSequences(project, tools: tools)
        precondition(rows.count == 1 && rows.first?.name == "Fixture" && rows.first?.id == "e8986a4b-dc86-4b36-a7f4-be7bddd5ba71")
        let production = out.appendingPathComponent("Saved sequence.mp4")
        for item in PremiereRender.allCases {
            for audio in PremiereSound.allCases {
                for metadata in [false, true] {
                    let pr = Worker.premiere(source: project, result: production, sequence: rows[0], render: item,
                                             audio: audio, mbps: 76, xmp: metadata, tools: tools, pipe: Pipe())
                    precondition(pr.executableURL?.lastPathComponent == "blood-premiere")
                    let expected = [project.path, production.path, "--sequence", rows[0].id, "--mode", item.rawValue,
                                    "--audio", audio.rawValue, "--mbps", "76"] + (metadata ? [] : ["--no-xmp"])
                    precondition(pr.arguments == expected)
                }
            }
        }
        print("Premiere sequence listing and all \(PremiereRender.allCases.count * PremiereSound.allCases.count * 2) rendering, audio and metadata configurations passed.")
        func suggestion(_ str: String) -> String? { URL(string:str).flatMap(ProjectHandoff.suggestedName) }
        let prefix = "bloodencoder://queue?project="
        precondition(suggestion("bloodencoder://fresh?project=Fresh%20Cut.prproj") == "Fresh Cut.prproj")
        precondition(suggestion("bloodencoder://fresh?project=Foo.prproj&auto=1") == nil)
        precondition(suggestion("bloodencoder://fresh?project=%2Ftmp%2Fmovie.prproj") == nil)
        precondition(suggestion("bloodencoder://start?project=Foo.prproj") == nil)
        precondition(suggestion(prefix+"Rough%20cut%20%E9%9F%B3.prproj") == "Rough cut 音.prproj")
        for invalid in ["a.prproj&auto=1","%2Ftmp%2Frushes.prproj","..%5Cx.prproj","%00.prproj",".x.prproj","x.mp4","x.prproj#1"] {
            precondition(suggestion(prefix+invalid)==nil,invalid)
        }
        let handoff = "bloodencoder://marked?project=Trial%20A.prproj&first=37&end=88&total=240&step=8467200000"
        let suggested = MarkedSequence.parse(URL(string:handoff)!)!
        precondition(suggested.project == "Trial A.prproj")
        precondition(suggested.arguments == ["--timeline","37:88","--expect-sequence","240:8467200000"])
        precondition(suggested.summary.contains("37–87"))
        for (old,bad) in [("=37","=-1"),("=37","=037"),("=37","=88"),("=88","=241"),("=240","=100000001"),
            ("=8467200000","=0"),("=8467200000","=254016000001"),("=37","=37&cmd=1"),("=88","=88&end=55"),
            ("Trial","%2Fpath%2FTrial"),("Trial","%00Trial"),("marked","origin@marked"),("marked","marked:8080"),
            ("marked","marked/path"),("bloodencoder","https"),("=8467200000","=8467200000#frag")] {
            let url=URL(string:handoff.replacingOccurrences(of:old,with:bad))!
            precondition(MarkedSequence.parse(url) == nil,bad)
        }
        let name = "Blood-Insert-1788000000000-54321.mp4"
        let req = "bloodencoder://replace?clip="+name+"&first=33&end=90&total=240"
        precondition(RangeHandoff.parse(URL(string:req)!) == RangeHandoff(clip:name,first:33,end:90,total:240))
        for invalid in ["first=033", "first=-1", "first=90","first=100","first=1%20","first=0&cmd=1"] {
            let url = URL(string:req.replacingOccurrences(of:"first=33",with:invalid))!
            precondition(RangeHandoff.parse(url)==nil,invalid)
        }
        for invalid in ["../"+name,"%2Ftmp%2F"+name,"movie.mov",name+"%00",name+"%0A"] {
            let url = URL(string:req.replacingOccurrences(of:name,with:invalid))!
            precondition(RangeHandoff.parse(url)==nil,invalid)
        }
        var revision = Revision(first:"45",end:"45",effect:.mono)
        precondition(revision.argument==nil)
        revision.end="60"
        precondition(revision.argument=="45:60:mono")
        revision.effect = .replacement
        precondition(revision.argument==nil)
        revision.replacement = URL(fileURLWithPath:"/tmp/clip with spaces.mp4")
        precondition(revision.argument=="45:60:file=/tmp/clip with spaces.mp4")
        revision.keepInsert = true
        precondition(revision.argument=="45:60:keep=/tmp/clip with spaces.mp4")
        revision.effect = .mono
        precondition(revision.argument=="45:60:mono")
        revision.keepInsert = false
        revision.effect = .mono
        let linksForMarks = try await Worker.sources(project,selection:suggested,tools:tools)
        precondition(linksForMarks.count == 1 && linksForMarks[0].resolvingSymlinksInPath() == master.resolvingSymlinksInPath())
        let markedProcess = Worker.process(source:project,result:out.appendingPathComponent("marked-output.mp4"),
            mode:.h264,mbps:15,linked:linksForMarks,revision:Revision(),cbr:false,profile:.parallel192,
            selection:suggested,pipe:Pipe(),tools:tools)
        let markedArgs = markedProcess.arguments!
        precondition(Array(markedArgs[2..<6]) == suggested.arguments)
        let linked = try await Worker.sources(project,tools:tools)
        precondition(linked.count == 1 && linked[0].resolvingSymlinksInPath() == master.resolvingSymlinksInPath())
        // Synthetic protocol test only. This suite never launches Adobe.
        let escaped = master.path.addingPercentEncoding(withAllowedCharacters: .alphanumerics)!
        let single = ["BEPLAN2","Take%20one","3840","2160","30","240","1","8",escaped,"120:240:vflip,0:120:rotate180"]
        func load(_ lines: [String]) throws -> AfterEffectsPlan {
            try AfterEffectsPlan(reply: Data(("\u{feff}"+lines.joined(separator:"\r")).utf8))
        }
        let comp = try load(single)
        precondition(comp.depth == 8)
        for depth in ["16","32"] {
            var deep = single
            deep[7] = depth
            let plan = try load(deep)
            precondition((try? plan.arguments(result: out, rate: 15, profile: .ae192, approved: [master])) == nil)
        }
        precondition(H264Profile.aeSound.picturePreset == .ae192 && H264Profile.ae192.sound(true) == .aeSound)
        precondition(H264Profile.prSound.picturePreset == .pr320 && H264Profile.pr320.sound(false) == .pr320)
        precondition(H264Profile.parallel320.sound(true) == .parallel320)
        precondition((try? comp.arguments(result: out, rate: 15, profile: .prSound, approved: [master])) == nil)
        precondition((try? comp.arguments(result: out, rate: 15, profile: .aeSound, approved: [master]))?.last == "ae-ame")
        precondition((try? comp.arguments(result: out, rate: 15, profile: .pr320, approved: [master])) == nil)
        precondition((try? comp.arguments(result: out, rate: 15, profile: .ae192, approved: [master]))?.last == "ae192")
        precondition(comp.name == "Take one" && comp.frames == 240 && comp.assets == [master])
        let second = out.appendingPathComponent("Unique う.副.mp4")
        let set = Array(single.prefix(6)) + ["2","8",escaped,"60:180:mirror",second.path.addingPercentEncoding(withAllowedCharacters: .alphanumerics)!,"0:120"]
        let multi = try load(set)
        precondition(multi.assets == [master,second])
        try await Worker.preflight(comp, approved: [master], tools: tools)
        do {
            try await Worker.preflight(multi, approved: [master], tools: tools)
            preconditionFailure("Missing AEP source accepted")
        } catch is AfterEffectsProblem {}
        for edits in ["120:240:mirror,0:121","1:2,,1:240","0:240:run","-1:239","0:0",";echo","0:240:mono"] {
            precondition((try? load(Array(single.dropLast()) + [edits])) == nil)
        }
        for wrong in ["BEERROR\nA%20test","BEBUSY","", "BEPLAN1\nA\n1\n1\n30\n1\n0"] {
            precondition((try? AfterEffectsPlan(reply: Data(wrong.utf8))) == nil)
        }
        for info in ["3840 2160 30 1 239 48000","1920 1080 30 1 240 48000","3840 2160 30000 1001 240 48000"] {
            precondition((try? comp.checkMedia(info,for:master)) == nil)
        }
        let assembled = try multi.arguments(result: out.appendingPathComponent("double.mp4"), rate: 25, profile: .parallel320, approved: [second,master])
        precondition(assembled.count == 8 && assembled[0] == "assemble" && assembled[1] == "h264+parallel320")
        precondition((try? comp.arguments(result: out, rate: 25, profile: .cpu320, approved: [master])) == nil)
        let directPipe = Pipe()
        let direct = try Worker.afterEffects(comp, result: out.appendingPathComponent("composition.mp4"),
                                             mbps: 24, approved: [master], profile: .parallel192,
                                             pipe: directPipe, tools: tools)
        precondition(direct.arguments?[4] == single.last && direct.environment?["BLOOD_UNCACHED_IO"] == "1")
        let directCompletion = try WorkerExit(start: direct)
        let directLog = String(decoding:directPipe.fileHandleForReading.readDataToEndOfFile(), as:UTF8.self)
        let directStatus = try await directCompletion.value()
        precondition(directStatus==0 && directLog.contains("Completed 240 frames"), directLog)
        print("Saved composition checks passed. Fresh 240-frame export, timing, missing media, and invalid edits.")
        let info = try await Worker.master(master,tools:tools)
        precondition(info.frames==240 && info.tagged_709)
        func check(_ label: String, _ mode: Mode, projectMode: Bool = false,
                   profile: H264Profile = .adaptive, cbr: Bool = false, local: Bool = false) async throws {
            let result = out.appendingPathComponent(label+".mp4")
            let pipe = Pipe()
            let p = Worker.process(source:projectMode ? project : master,result:result,mode:mode,
                mbps:profile.bitrate ?? 24, linked:projectMode ? linked : [], revision:revision,
                cbr:cbr,profile:profile,saveMap:profile.bitrate != nil,
                previous:out.appendingPathComponent(projectMode ? "main192.mp4" : "main320.mp4"),
                localRecut:local, pipe:pipe,tools:tools)
            if local { precondition(p.arguments?.last == (projectMode ? "--local" : "local")) }
            let completion = try WorkerExit(start: p)
            let meter = WorkerFootprint(p.processIdentifier)
            let log=String(decoding:pipe.fileHandleForReading.readDataToEndOfFile(),as:UTF8.self)
            let status = try await completion.value()
            let peak = await meter.finish()
            precondition((peak ?? 0)>0,"No process footprint for " + label)
            precondition(status==0,log)
            precondition(FileManager.default.fileExists(atPath:result.path),log)
            precondition(log.contains("240 240"),log)
            let reports = log.split(separator:"\n").compactMap { FrameReport(String($0)) }
            precondition(reports.count==1 && reports[0].total==240,log)
            switch mode {
                case .premiere: preconditionFailure("A Premiere render uses the Adobe session helper.")
                case .h264,.hevc: precondition(reports[0].encoded==240,log)
                case .copy,.smart,.recut: precondition(reports[0].copied==240,log)
                case .revision: precondition(reports[0].copied>0 && reports[0].encoded>=15,log)
            }
            if mode == .revision { precondition(reports[0].patch == revision.localPlayback,log) }
            print("Worker passed",label,reports[0].summary)
        }
        try await check("original",.copy)
        try await check("copy-local",.copy,local:true)
        try await check("copy-local-project",.copy,projectMode:true,local:true)
        try await check("project",.copy,projectMode:true)
        try await check("smart",.smart,projectMode:true)
        try await check("h264",.h264,profile:.cbr)
        try await check("main192",.h264,profile:.main192)
        try await check("main320",.h264,projectMode:true,profile:.main320)
        try await check("ae192",.h264,profile:.ae192)
        try await check("pr320",.h264,projectMode:true,profile:.pr320)
        try await check("parallel192",.h264,profile:.parallel192)
        try await check("parallel320",.h264,projectMode:true,profile:.parallel320)
        try await check("cpu192",.h264,projectMode:true,profile:.cpu192)
        try await check("cpu320",.h264,profile:.cpu320)
        try await check("movie-recut",.recut)
        try await check("project-recut",.recut,projectMode:true)
        try await check("local-recut",.recut,local:true)
        try await check("local-project",.recut,projectMode:true,local:true)
        try await check("HEVC",.hevc)
        try await check("revision",.revision)
        revision.localPlayback=true
        try await check("local-revision",.revision)
        let same = try await CompareMovies.run(reference: master, candidate: out.appendingPathComponent("original.mp4"),
            tools: tools) { _,_,_,_ in }
        precondition(same.primary.video.exactFrames == 240 && same.baseline == nil)
        let three = try await CompareMovies.run(reference: out.appendingPathComponent("original.mp4"),
            candidate: out.appendingPathComponent("ae192.mp4"), repeatExport: out.appendingPathComponent("project.mp4"),
            tools: tools) { _,_,_,_ in }
        precondition(three.interpretation != nil && three.baseline?.video.exactFrames == 240)
        precondition(three.primary.video.squaredError > 0 && three.primary.video.squaredError == three.secondary?.video.squaredError)
        let report = try JSONSerialization.jsonObject(with: three.data) as? [String: Any]
        precondition(report?["schema"] as? Int == 2 && report?.count == 5)
        let comparison = report?["frameReview"] as? [String:Any]
        precondition(comparison?["referenceAgrees"] as? Int == 240)
        precondition(three.frameReview?.changedOnStableFrame == 240 - three.primary.video.exactFrames)
        precondition(three.frameReview?.firstStableChange == three.primary.video.firstChange)
        var control = ReferenceFrames()
        try control.add(0, 0, 0)
        try control.add(90, 10, 80)
        try control.add(1000, 0, 1000)
        try control.add(1, 1, 0)
        try control.add(40, 40, 60)
        precondition(control.matchesEither == 2 && control.withinBoth == 1 && control.exceedsOne == 1)
        precondition(control.exceedsBoth == 1 && control.changedOnStableFrame == 1 && control.firstStableChange == 3)
        precondition(control.largestExcessFrame == 3 && control.largestExcess == 1)
        do {
            try control.add(0, 7, 3)
            preconditionFailure("Inconsistent frame triplet accepted")
        } catch is CompareMovies.Failure {}
        do {
            _ = try await CompareMovies.run(reference: master, candidate: master, tools: tools) { _,_,_,_ in }
            preconditionFailure("Repeated path accepted as an independent render")
        } catch is CompareMovies.Failure {}
        print("Swift checks passed for 21 export choices, the composition reader and both comparison modes.")
    }
}
