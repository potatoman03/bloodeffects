import AppKit
import SwiftUI
import UniformTypeIdentifiers

@MainActor
final class ExportQueue: ObservableObject {
    @Published var jobs: [ExportJob] = []
    @Published var folder: URL?
    @Published var mode: Mode = .h264
    @Published var bitrate: Int = 15
    @Published var premiereRender: PremiereRender = .automatic
    @Published var premiereSound: PremiereSound = .adobe
    @Published var premiereXMP = true
    var showBitrate: Bool {
        mode != .copy && mode != .recut && !(mode == .premiere && premiereRender == .reuse)
    }
    var guidance: String {
        if mode == .premiere { return premiereRender.detail + " " + premiereSound.detail }
        if mode == .h264 { return profile.guidance }
        return mode.hint
    }
    func selectPremiere(_ video: PremiereRender) {
        guard !active else { return }
        mode = .premiere
        premiereRender = video
        bitrate = 76
        saveMap = false
    }
    func chooseMode(_ next: Mode) {
        if next == .premiere { selectPremiere(premiereRender) }
        else {
            if mode == .premiere && next == .h264 { selectMatch(premiere: true) }
            mode = next
        }
    }
    @Published var ranges = ""
    var moviesOnly: Bool {
        mode != .premiere && mode != .revision && pending > 0 && jobs.allSatisfy { job in
            job.status != .pending || !(["prproj","aep"].contains(job.source.pathExtension.lowercased()))
        }
    }
    private var currentRanges = ""
    @Published var cbr = false
    @Published var saveMap = false
    @Published var localRecut = false
    @Published var localCopy = false
    @Published var previous: URL?
    @Published var profile: H264Profile = .ae192
    @Published var showingComparison = false
    @Published var active = false
    @Published var revision = Revision()
    @Published var alert = ""
    var pending: Int { jobs.filter { $0.status == .pending }.count }
    private var worker: Process?
    private var opening: Task<AfterEffectsPlan, Error>?
    private var stopping = false
    private var selected = Set<String>()
    static let extensions = ["mp4","mov","m4v","prproj","aep"]
    func selectMatch(premiere: Bool) {
        guard !active else { return }
        mode = .h264
        profile = (premiere ? H264Profile.pr320 : .ae192).sound(profile.adobeSound)
        bitrate = premiere ? 76 : 15
        saveMap = false
    }

    func selectFresh(highRate: Bool) {
        guard !active else { return }
        mode = .h264
        profile = highRate ? .parallel320 : .parallel192
        bitrate = highRate ? 76 : 15
        saveMap = false
    }

    func add(_ urls: [URL], selection: MarkedSequence? = nil) {
        guard !active else {
            alert = "Finish or stop the current export before adding files."
            return
        }
        // A saved project dropped on a new queue should render its edits.
        // Keep explicit local choices and marked-range handoffs intact.
        if pending == 0 && selection == nil && mode == .h264 && profile == .ae192 &&
           !urls.isEmpty && urls.allSatisfy({ $0.pathExtension.lowercased() == "prproj" }) {
            selectPremiere(.automatic)
        }
        // For a new project queue choose the corresponding color pipeline.
        // Keep explicit parallel, smart-cut and recut choices intact.
        if pending == 0 && mode == .h264 && profile.matching && urls.count == 1,
           let ext = urls.first?.pathExtension.lowercased(), ["prproj","aep"].contains(ext),
           (ext == "prproj") != (profile.picturePreset == .pr320) {
            selectMatch(premiere: ext == "prproj")
        }
        for u in urls where u.isFileURL {
            let file = u.standardizedFileURL
            selected.insert(file.path)
            if !Self.extensions.contains(file.pathExtension.lowercased()) {
                alert = "Choose a movie or a saved Premiere Pro or After Effects project."
            } else if !jobs.contains(where: { $0.source == file && ($0.status == .pending || $0.status == .working) }) {
                jobs.append(ExportJob(source: file, selection: selection))
            }
        }
    }
    func open(_ url: URL) {
        if url.isFileURL {
            add([url])
            return
        }
        if let range = RangeHandoff.parse(url) {
            openInsert(range)
            return
        }
        let selection = MarkedSequence.parse(url)
        guard let name = selection?.project ?? ProjectHandoff.suggestedName(url) else {
            alert = "Expected the name of a saved Premiere project."
            return
        }
        guard !active else {
            alert = "Finish or stop this export before opening another project from Premiere."
            return
        }
        let panel = NSOpenPanel()
        let fresh = url.host == "fresh" || selection != nil
        guard !fresh || pending == 0 else {
            alert = "Finish the queued exports before switching to a fresh H.264 export."
            return
        }
        panel.title = fresh ? "Set up a fresh H.264 export" : "Open a saved Premiere project"
        panel.message = (selection.map { $0.summary + ". " } ?? "") + "Choose " + name + ". " + (fresh
            ? "This selects Match Premiere at 76 Mbps. Review the settings before you export."
            : "The export will use the edits saved on disk.")
        panel.allowedContentTypes = [UTType(filenameExtension: "prproj") ?? .data]
        panel.prompt = "Add Project"
        if panel.runModal() == .OK, let chosen = panel.url {
            guard chosen.lastPathComponent == name else {
                alert = "Select the project sent from Premiere or add another one with Add Files."
                return
            }
            if fresh {
                guard !active && pending == 0 else {
                    alert = "Finish the other exports first."
                    return
                }
                selectMatch(premiere: true)
                ranges = ""
            }
            add([chosen], selection: selection)
        }
    }
    private func openInsert(_ range: RangeHandoff) {
        guard !active && pending == 0 else {
            alert = "Finish or clear the queue before revising a master."
            return
        }
        let insert = NSOpenPanel()
        insert.title = "Choose the finished Premiere render"
        insert.prompt = "Use Insert"
        insert.message = "Choose " + range.clip + ". The replacement must contain exactly " + String(range.end-range.first) + " pictures."
        insert.allowedContentTypes = [.movie]
        guard insert.runModal() == .OK, let patch = insert.url else { return }
        guard patch.lastPathComponent == range.clip else {
            alert = "Choose the file that Premiere just rendered. To use a different movie, choose Revise."
            return
        }
        let select = NSOpenPanel()
        select.title = "Choose the original master"
        select.prompt = "Check Master"
        select.allowedContentTypes = [.movie]
        select.message = "Select an existing H.264 master of this sequence. All sound and every edit outside the selected range will come from this file."
        guard select.runModal() == .OK, let master = select.url, master != patch else { return }
        active = true
        stopping = false
        Task {
            do {
                let info = try await Worker.master(master)
                active = false
                guard !stopping else { return }
                guard info.frames == range.total && info.tagged_709 else {
                    alert = "Choose a fully tagged Rec.709 H.264 master with exactly " + String(range.total) + " frames."
                    return
                }
                mode = .revision
                if info.decode_lead == 2, let target = info.target_mbps, (1...250).contains(target) {
                    bitrate = target
                }
                revision = Revision(first:String(range.first),end:String(range.end),effect:.replacement,replacement:patch)
                add([master])
            } catch {
                active = false
                alert = error.localizedDescription
            }
        }
    }
    func browse() {
        guard !active else { return }
        let panel = NSOpenPanel()
        panel.title = "Add to export queue"
        panel.allowsMultipleSelection = true
        panel.allowedContentTypes = Self.extensions.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK { add(panel.urls) }
    }
    func choosePrevious() {
        guard !active else { return }
        let panel = NSOpenPanel()
        panel.title = "Choose a previous Blood export"
        panel.prompt = "Use Delivery"
        panel.allowedContentTypes = [.mpeg4Movie]
        panel.message = "Choose an H.264 Main movie created with Save edit map enabled. Only the shots in that file can be used."
        if panel.runModal() == .OK { previous = panel.url }
    }
    func chooseFolder() {
        let panel = NSOpenPanel()
        panel.title = "Choose the export folder"
        panel.message = "Choose where to save new MP4 files. Existing files will be left in place."
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.prompt = "Use Folder"
        panel.directoryURL = folder
        if panel.runModal() == .OK { folder = panel.url }
    }
    func stop() {
        stopping = true
        opening?.cancel()
        if let p = worker, p.isRunning { p.terminate() }
    }
    func start() {
        guard !active && pending > 0 else { return }
        guard mode == .copy || mode == .recut || (1...500).contains(bitrate) else { alert = "Use 1 to 500 Mbps.";return }
        if mode == .premiere {
            guard jobs.allSatisfy({ $0.status != .pending || $0.source.pathExtension.lowercased() == "prproj" }) else {
                alert = "Queue saved Premiere projects only. For movies, choose H.264 or another movie format."
                return
            }
            guard !showBitrate || (1...250).contains(bitrate) else {
                alert = "Use 1 to 250 Mbps for a Premiere render."
                return
            }
        }
        if jobs.contains(where: { $0.status == .pending && $0.selection != nil }), mode != .h264 {
            alert = "Choose H.264 for this marked Premiere range."
            return
        }
        if jobs.contains(where: { $0.status == .pending && $0.source.pathExtension.lowercased() == "aep" }),
           mode != .h264 || !AfterEffectsPlan.compatible(profile) || (saveMap && profile.supportsMap) {
            alert = "For saved After Effects projects, use Match After Effects, Main or Parallel with Save edit map off."
            return
        }
        if mode == .h264 && profile.picturePreset == .ae192 &&
           jobs.contains(where: { $0.status == .pending && $0.source.pathExtension.lowercased() == "prproj" }) {
            alert = "Use Match Premiere for a Premiere project. Check projects from different hosts in separate queues."
            return
        }
        if mode == .recut && (pending != 1 || previous == nil) {
            alert = "Queue one original movie or single-source project and choose its earlier delivery."
            return
        }
        if mode == .revision {
            guard pending == 1, let movie = jobs.first(where: { $0.status == .pending }),
                  movie.source.pathExtension.lowercased() != "prproj" else {
                alert = "Revise works on one exported master. Queue a single H.264 movie."
                return
            }
            guard (1...250).contains(bitrate) else {
                alert = "Set the bitrate for changed frames to 1–250 Mbps."
                return
            }
            guard revision.argument != nil else {
                alert = "Check the frame range and any replacement file. Frame counting begins at 0. The end frame is excluded."
                return
            }
        }
        currentRanges = moviesOnly ? ranges.filter { !$0.isWhitespace } : ""
        guard currentRanges.utf8.count <= 64000 else {
            alert = "Use a shorter frame list or process the movie in sections."
            return
        }
        // A user-selected destination grants access to the location needed
        // for the temporary file and the no-replace publish step.
        if folder == nil {
            chooseFolder()
            guard folder != nil else { return }
        }
        active = true
        stopping = false
        Task {
            while !stopping, let i = jobs.firstIndex(where: { $0.status == .pending }) {
                await run(i)
            }
            if !stopping && !jobs.contains(where:{ $0.status == .failed }) { ranges = "" }
            active = false
        }
    }
    private func destination(_ source: URL) -> URL {
        // The folder is selected before processing and locked for this queue.
        let base = folder!
        let title = source.deletingPathExtension().lastPathComponent + " • " + (mode == .copy ? "Blood" : mode.rawValue)
        var url = base.appendingPathComponent(title + ".mp4")
        var n = 2
        while FileManager.default.fileExists(atPath: url.path) {
            url = base.appendingPathComponent(title + " (\(n)).mp4")
            n += 1
        }
        return url
    }
    private func chooseSequence(_ rows: [PremiereSequence], project: URL) -> PremiereSequence? {
        let panel = NSAlert()
        panel.messageText = "Render " + project.lastPathComponent + "?"
        panel.informativeText = """
        Choose a top-level sequence. Blood renders the full version saved on disk. Save your edits in Premiere first and quit Media Encoder.

        Only open a project you trust. A private Media Encoder 2027 session will read its media and load installed plug-ins.

        """ + premiereRender.name + " · " + premiereSound.name
        let menu = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 340, height: 28))
        let names = Dictionary(grouping: rows, by: { $0.name })
        for (n, row) in rows.enumerated() {
            let detail = names[row.name]?.count == 1 ? "" : " · " + String(row.id.prefix(8))
            menu.addItem(withTitle: String(n+1) + ". " + row.name + detail)
        }
        menu.selectItem(at: 0)
        panel.accessoryView = menu
        panel.addButton(withTitle: "Render Sequence")
        panel.addButton(withTitle: "Cancel")
        guard panel.runModal() == .alertFirstButtonReturn, rows.indices.contains(menu.indexOfSelectedItem) else { return nil }
        return rows[menu.indexOfSelectedItem]
    }
    private func run(_ i: Int) async {
        let source = jobs[i].source
        var linked: [URL] = []
        var composition: AfterEffectsPlan?
        let aep = source.pathExtension.lowercased() == "aep"
        var sequence: PremiereSequence?
        if mode == .premiere {
            do {
                jobs[i].status = .working
                jobs[i].message = "Reading saved Premiere sequences…"
                let rows = try await Worker.premiereSequences(source)
                guard !stopping, let item = chooseSequence(rows, project: source) else {
                    jobs[i].status = .failed
                    jobs[i].message = "Cancelled"
                    return
                }
                sequence = item
            } catch {
                jobs[i].status = .failed
                jobs[i].message = stopping ? "Cancelled" : error.localizedDescription
                return
            }
        } else if aep || source.pathExtension.lowercased() == "prproj" {
            do {
                jobs[i].status = .working
                let assets: [URL]
                if aep {
                    let panel = NSAlert()
                    panel.messageText = "Open " + source.lastPathComponent + " in After Effects?"
                    panel.informativeText = "Only open projects you trust. After Effects 2027 will start in the background and may read linked footage and load installed plug-ins. Blood uses the saved range of the single Render Queue item. With no queued item, it reads the only full composition. The project closes without saving. You can review the source files before encoding."
                    panel.addButton(withTitle: "Open Project")
                    panel.addButton(withTitle: "Cancel")
                    guard panel.runModal() == .alertFirstButtonReturn else {
                        jobs[i].status = .failed
                        jobs[i].message = "Cancelled"
                        return
                    }
                    jobs[i].message = "Opening a background copy of After Effects…"
                    let read = Task.detached(priority: .userInitiated) { try AfterEffectsReader.load(source) }
                    opening = read
                    defer { opening = nil }
                    let plan = try await read.value
                    composition = plan
                    jobs[i].message = "Checking " + plan.name + "…"
                    assets = plan.assets
                } else {
                    jobs[i].message = "Reading edit points…"
                    assets = try await Worker.sources(source, selection: jobs[i].selection)
                }
                if stopping {
                    jobs[i].status = .failed
                    jobs[i].message = "Cancelled"
                    return
                }
                var missing = Set(assets.map(\.path)).subtracting(selected)
                while let path = missing.sorted().first {
                    let panel = NSOpenPanel()
                    panel.title = missing.count == 1 ? "Choose the linked movie" : "Choose the linked movies"
                    panel.prompt = "Use Source"
                    panel.allowsMultipleSelection = missing.count > 1
                    let names = missing.sorted().prefix(4).map { ($0 as NSString).lastPathComponent }.joined(separator:", ")
                    panel.message = "Choose " + names + (missing.count > 4 ? " and " + String(missing.count-4) + " more" : "") +
                        ". The encoder only reads the original media selected for this project."
                    panel.allowedContentTypes = [UTType.movie]
                    guard panel.runModal() == .OK else {
                        jobs[i].status = .failed
                        jobs[i].message = "Cancelled"
                        return
                    }
                    let chosen = Set(panel.urls.map { $0.standardizedFileURL.path })
                    if chosen.isEmpty || !chosen.isSubset(of: missing) {
                        jobs[i].status = .failed
                        jobs[i].message = "Select the original file at " + path
                        return
                    }
                    selected.formUnion(chosen)
                    missing.subtract(chosen)
                }
                if let plan = composition {
                    try await Worker.preflight(plan, approved: assets)
                }
                linked = assets
            } catch {
                jobs[i].status = .failed
                jobs[i].message = stopping ? "Cancelled" : error.localizedDescription
                return
            }
        }
        guard !stopping else {
            jobs[i].status = .failed
            jobs[i].message = "Cancelled"
            return
        }
        let result = destination(source)
        let pipe = Pipe()
        let proc: Process
        if let sequence {
            proc = Worker.premiere(source: source, result: result, sequence: sequence, render: premiereRender,
                                   audio: premiereSound, mbps: showBitrate ? bitrate : 76, xmp: premiereXMP, pipe: pipe)
        } else if let plan = composition {
            do {
                proc = try Worker.afterEffects(plan, result: result, mbps: bitrate, approved: linked, profile: profile, pipe: pipe)
            } catch {
                jobs[i].status = .failed
                jobs[i].message = error.localizedDescription
                return
            }
        } else {
            proc = Worker.process(source: source, result: result, mode: mode, mbps: bitrate, linked: linked, revision: revision, cbr: cbr, profile: profile, selection: jobs[i].selection, ranges: currentRanges, saveMap: saveMap, previous: previous, localRecut: mode == .copy ? localCopy : localRecut, pipe: pipe)
        }
        worker = proc
        jobs[i].status = .working
        jobs[i].start = Date()
        jobs[i].message = "Inspecting media…"
        var diagnostic = ""
        var premierePeak: UInt64?
        var delivery: PremiereResult?
        var report: FrameReport?
        do {
            let completion = try WorkerExit(start: proc)
            let meter = WorkerFootprint(proc.processIdentifier)
            for try await line in pipe.fileHandleForReading.bytes.lines {
                if let result = PremiereResult(line) {
                    delivery = result
                } else if line.hasPrefix("Premiere peak ") {
                    premierePeak = UInt64(line.dropFirst("Premiere peak ".count))
                } else if line.hasPrefix("Premiere • ") {
                    let text = String(line.dropFirst("Premiere • ".count))
                    if let mark = text.firstIndex(of: "%"), let n = Double(text[..<mark]), (0...100).contains(n) {
                        jobs[i].progress = n / 100
                    }
                    jobs[i].message = text
                } else if line.hasPrefix("render ") || line.hasPrefix("progress ") {
                    let parts = line.split(separator: " ")
                    if parts.count == 3, let count = Double(parts[1]), let total = Double(parts[2]), total>0 {
                        jobs[i].progress = count / total
                        jobs[i].message = "\(Int(count).formatted()) of \(Int(total).formatted()) frames"
                    }
                } else if let stats = FrameReport(line) {
                    report = stats
                } else if line.hasPrefix("Checking ") || line.hasPrefix("Preparing audio track ") ||
                            line.hasPrefix("Encoding the timeline in Media Encoder") ||
                            line.hasPrefix("Adobe AAC ready.") || line.hasPrefix("Video only. Skipping Media Encoder.") {
                    jobs[i].message = line
                } else if !line.isEmpty {
                    if !line.hasPrefix("Completed") { diagnostic = line }
                }
            }
            let status = try await completion.value()
            let measured = await meter.finish()
            jobs[i].peakBytes = sequence == nil ? measured : premierePeak
            guard status == 0, FileManager.default.fileExists(atPath: result.path) else {
                jobs[i].status = .failed
                jobs[i].message = stopping ? "Cancelled" : diagnostic.isEmpty ? "Export failed. Check the source and destination." : diagnostic
                worker = nil
                return
            }
            let seconds = Date().timeIntervalSince(jobs[i].start ?? Date())
            jobs[i].status = .done
            jobs[i].result = result
            jobs[i].report = report
            if let sequence {
                let detail = delivery?.summary(requested: premiereRender, sound: premiereSound)
                    ?? (premiereRender.name + " · " + premiereSound.name)
                jobs[i].premiereReport = sequence.name + " · " + detail
            }
            jobs[i].progress = 1
            jobs[i].message = "\(result.lastPathComponent)  ·  " + String(format: "%.2f s",seconds)
        } catch {
            if proc.isRunning { proc.terminate() }
            jobs[i].status = .failed
            jobs[i].message = error.localizedDescription
        }
        worker = nil
    }
}
