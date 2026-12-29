import Foundation

enum Worker {
    private static var bundled: URL { Bundle.main.resourceURL!.appendingPathComponent("Tools") }
    private static func inspect<T: Decodable>(_ program: URL, _ args: [String], as type: T.Type) async throws -> T {
        try await Task.detached(priority:.userInitiated) {
            let p = Process(), pipe = Pipe()
            p.executableURL = program
            p.arguments = args
            p.standardOutput = pipe
            p.standardError = pipe
            p.standardInput = FileHandle.nullDevice
            var env = ProcessInfo.processInfo.environment
            env["PATH"] = "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
            env["PYTHONDONTWRITEBYTECODE"] = "1"
            p.environment = env
            let completion = try WorkerExit(start: p)
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            let status = try await completion.value()
            guard status == 0,
                  let info = try? JSONDecoder().decode(T.self, from: data) else {
                let text = String(data:data,encoding:.utf8)?.trimmingCharacters(in:.whitespacesAndNewlines) ?? ""
                throw NSError(domain:"BloodEncoder",code:1,userInfo:[NSLocalizedDescriptionKey:
                    text.isEmpty ? "Could not read this file." : text])
            }
            return info
        }.value
    }
    private struct Links: Decodable {
        let source: String?
        let sources: [String]?
    }
    static func sources(_ project: URL, selection: MarkedSequence? = nil, tools: URL? = nil) async throws -> [URL] {
        let program = (tools ?? bundled).appendingPathComponent("premiere-export")
        let row = try await inspect(program, [project.path,"--source-only"] + (selection?.arguments ?? []), as: Links.self)
        let paths = row.sources ?? (row.source.map { [$0] } ?? [])
        guard !paths.isEmpty, paths.allSatisfy({ $0.hasPrefix("/") }) else { throw CocoaError(.fileReadCorruptFile) }
        return paths.map { URL(fileURLWithPath:$0, isDirectory:false) }
    }
    static func premiereSequences(_ project: URL, tools: URL? = nil) async throws -> [PremiereSequence] {
        let program = (tools ?? bundled).appendingPathComponent("blood-premiere")
        let rows = try await inspect(program, [project.path, "--list"], as: [PremiereSequence].self)
        guard !rows.isEmpty else { throw CocoaError(.fileReadCorruptFile) }
        return rows
    }
    static func premiere(source: URL, result: URL, sequence: PremiereSequence,
                         render: PremiereRender, audio: PremiereSound, mbps: Int, xmp: Bool,
                         tools: URL? = nil, pipe: Pipe) -> Process {
        let p = Process()
        p.executableURL = (tools ?? bundled).appendingPathComponent("blood-premiere")
        p.arguments = [source.path, result.path, "--sequence", sequence.id, "--mode", render.rawValue,
                       "--audio", audio.rawValue, "--mbps", String(mbps)] + (xmp ? [] : ["--no-xmp"])
        p.standardInput = FileHandle.nullDevice
        p.standardOutput = FileHandle.nullDevice
        p.standardError = pipe
        var env = ProcessInfo.processInfo.environment
        env["PATH"] = "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        p.environment = env
        return p
    }
    struct Master: Decodable {
        let frames: Int
        let tagged_709: Bool
        let target_mbps: Int?
        let decode_lead: Int?
    }
    static func master(_ url: URL, tools: URL? = nil) async throws -> Master {
        try await inspect((tools ?? bundled).appendingPathComponent("blood-revise"), ["info",url.path], as: Master.self)
    }

    /// The user approves the project first and then its media. Run a metadata
    /// probe only for approved, unique files. The renderer rechecks each range.
    static func preflight(_ plan: AfterEffectsPlan, approved: [URL], tools: URL? = nil) async throws {
        let program = (tools ?? bundled).appendingPathComponent("blood-encoder")
        guard Set(approved.map(\.standardizedFileURL)) == Set(plan.assets) else {
            throw AfterEffectsProblem("Select the original linked movies before exporting.")
        }
        try await Task.detached(priority: .userInitiated) {
            let files = plan.assets
            for file in files {
                try Task.checkCancellation()
                guard try file.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
                    throw AfterEffectsProblem("A linked movie is not a regular file.")
                }
            }
            // Retain one movie index at a time in the inspector. Bound both
            // argument bytes and file count. Preserve input order on errors.
            var i = 0
            while i < files.count {
                try Task.checkCancellation()
                var next = i
                var bytes = 0
                while next < files.count && next - i < 128 {
                    let count = files[next].path.utf8.count + 1
                    if next > i && bytes + count > 65_536 { break }
                    bytes += count
                    next += 1
                }
                let group = files[i..<next]
                let tool = Process(), pipe = Pipe()
                tool.executableURL = program
                tool.arguments = ["inspect"] + group.map(\.path)
                var environment = ProcessInfo.processInfo.environment
                environment["BLOOD_UNCACHED_IO"] = "1"
                tool.environment = environment
                tool.standardInput = FileHandle.nullDevice
                tool.standardOutput = pipe
                tool.standardError = FileHandle.nullDevice
                let completion = try WorkerExit(start: tool)
                let data = pipe.fileHandleForReading.readDataToEndOfFile()
                let status = try await completion.value()
                let lines = String(decoding: data, as: UTF8.self).split(whereSeparator: \.isNewline)
                guard status == 0, lines.count == group.count else {
                    let file = files[min(next - 1, i + lines.count)]
                    throw AfterEffectsProblem("Could not inspect " + file.lastPathComponent + ".")
                }
                for (url, line) in zip(group, lines) {
                    try plan.checkMedia(String(line), for: url)
                }
                i = next
            }
        }.value
    }

    static func afterEffects(_ plan: AfterEffectsPlan, result: URL, mbps: Int, approved: [URL],
                             profile: H264Profile, pipe: Pipe, tools: URL? = nil) throws -> Process {
        let args = try plan.arguments(result: result, rate: mbps, profile: profile, approved: approved)
        let p = process(source: plan.parts[0].url, result: result, mode: .h264, mbps: mbps,
                        linked: [], revision: Revision(), cbr: false, profile: profile, pipe: pipe, tools: tools)
        p.arguments = args
        return p
    }

    static func process(source: URL, result: URL, mode: Mode, mbps: Int, linked: [URL], revision: Revision,
                        cbr: Bool, profile: H264Profile, selection: MarkedSequence? = nil, ranges: String = "", saveMap: Bool = false, previous: URL? = nil, localRecut: Bool = false, pipe: Pipe, tools: URL? = nil) -> Process {
        let tools = tools ?? bundled
        let p = Process()
        let project = source.pathExtension.lowercased() == "prproj"
        let movieTool = mode == .h264 && profile.adobeSound ? "blood-sound" : "blood-encoder"
        p.executableURL = tools.appendingPathComponent(project ? "premiere-export" : movieTool)
        var args = [source.path, result.path]
        let mapped = saveMap && mode == .h264 && profile.supportsMap
        if mode == .recut {
            if project {
                args += ["--recut", previous?.path ?? ""]
                for url in linked { args += ["--approved",url.path] }
            } else {
                args = ["recut",source.path,previous?.path ?? "",result.path,ranges.isEmpty ? "all" : ranges]
            }
            if localRecut { args.append(project ? "--local" : "local") }
        } else if mode == .revision {
            p.executableURL = tools.appendingPathComponent("blood-revise")
            args.append(contentsOf: [String(mbps),revision.argument ?? ""])
        } else if project {
            args += selection?.arguments ?? []
            if mapped { args.append("--save-map") }
            args.append(contentsOf: ["--mode", mode.argument, "--mbps", String(mbps)])
            for url in linked { args.append(contentsOf: ["--approved",url.path]) }
        } else {
            args.insert(mapped ? "master" : mode.argument, at: 0)
            if mode != .copy { args.append(String(mbps)) }
        }
        let specification = ranges.isEmpty ? "all" : ranges
        if mode == .copy && localRecut {
            args += project ? ["--local"] : [specification,"local"]
        } else if mode == .h264, let tuning = profile.argument {
            args += project ? ["--profile",tuning] : [specification,tuning]
        } else if mode == .hevc && cbr {
            args += project ? ["--cbr"] : [specification,"cbr"]
        } else if !project && mode != .revision && mode != .recut && !ranges.isEmpty {
            args.append(ranges)
        }
        p.arguments = args
        var env = ProcessInfo.processInfo.environment
        env["PATH"] = "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        env["BLOOD_PROGRESS"] = "1"
        if mode == .h264 && (profile.matching || profile == .parallel192 || profile == .parallel320) {
            env["BLOOD_UNCACHED_IO"] = "1"
        }
        if mode == .revision {
            env["BLOOD_CPU_DECODE"] = revision.preferCPU ? "1" : nil
            env["BLOOD_LOCAL_REVISION"] = revision.localPlayback ? "1" : nil
        }
        p.environment = env
        p.standardInput = FileHandle.nullDevice
        p.standardOutput = FileHandle.nullDevice
        p.standardError = pipe
        return p
    }
}
