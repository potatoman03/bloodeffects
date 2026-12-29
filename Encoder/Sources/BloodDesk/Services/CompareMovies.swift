import Foundation

enum CompareMovies {
    struct Failure: LocalizedError {
        let text: String
        var errorDescription: String? { text }
    }

    static func analyze(_ reference: URL, _ candidate: URL, worker: Process, tools: URL? = nil, errors: FrameErrors? = nil,
                        progress: @escaping @Sendable (Int, Int) async -> Void) async throws -> (Comparison, Data) {
        let folder = tools ?? Bundle.main.resourceURL!.appendingPathComponent("Tools")
        let log = Pipe()
        let json = Pipe()
        worker.executableURL = folder.appendingPathComponent("blood-compare")
        worker.arguments = (errors == nil ? [] : ["--frame-errors"]) + [reference.path, candidate.path]
        worker.standardInput = FileHandle.nullDevice
        worker.standardOutput = json
        worker.standardError = log
        try Task.checkCancellation()
        let completion = try WorkerExit(start: worker)
        return try await withTaskCancellationHandler {
            var reason = ""
            do {
                // The report is one small JSON object. Drain both pipes while
                // the process is live, including when a decoder is verbose.
                let output = Task.detached {
                    try json.fileHandleForReading.readToEnd() ?? Data()
                }
                for try await line in log.fileHandleForReading.bytes.lines {
                    let parts = line.split(separator: " ")
                    if parts.count == 3, parts[0] == "sample-error", let index = Int(parts[1]),
                       let error = UInt64(parts[2]), let errors {
                        try errors.record(index, error)
                    } else if parts.count == 3, parts[0] == "frames", let n = Int(parts[1]), let total = Int(parts[2]) {
                        await progress(n, total)
                    } else if line == "audio" {
                        await progress(0, 0)
                    } else if !line.isEmpty {
                        reason = String(line.suffix(400))
                    }
                }
                let data = try await output.value
                let status = try await completion.value()
                guard status == 0 else {
                    throw Failure(text: reason.isEmpty ? "The comparison could not finish." : reason)
                }
                let result = try JSONDecoder().decode(Comparison.self, from: data)
                guard result.schema == 1, result.video.frames > 0, result.video.fpsNumerator > 0 else {
                    throw Failure(text: "The comparison report is incomplete.")
                }
                try errors?.prepare(result.video)
                return (result, data)
            } catch {
                if worker.isRunning { worker.terminate() }
                throw error
            }
        } onCancel: {
            if worker.isRunning { worker.terminate() }
        }
    }
}

extension CompareMovies {
    private struct Snapshot: Equatable {
        let device: Int32
        let inode: UInt64
        let size: Int64
        let seconds, nanos: Int

        init(_ url: URL) throws {
            var s = stat()
            guard url.isFileURL, stat(url.path, &s) == 0, s.st_mode & S_IFMT == S_IFREG else {
                throw Failure(text: "Choose accessible local movie files.")
            }
            device = s.st_dev
            inode = s.st_ino
            size = s.st_size
            seconds = s.st_mtimespec.tv_sec
            nanos = s.st_mtimespec.tv_nsec
        }
    }

    static func run(reference: URL, candidate: URL, repeatExport: URL? = nil, tools: URL? = nil,
                    progress: @escaping @Sendable (String, Int, Int, Double) async -> Void) async throws -> ComparisonRun {
        let inputs = [reference, candidate] + (repeatExport.map { [$0] } ?? [])
        let snapshots = try inputs.map(Snapshot.init)
        for i in inputs.indices {
            for j in 0..<i where snapshots[i].device == snapshots[j].device && snapshots[i].inode == snapshots[j].inode {
                throw Failure(text: "Choose a different file for each export.")
            }
        }
        let pairs = [(0, 1, "Reference and candidate", "referenceCandidate"),
                     (0, 2, "Reference and repeat", "referenceRepeat"),
                     (2, 1, "Repeat and candidate", "repeatCandidate")]
        let count = repeatExport == nil ? 1 : pairs.count
        let logs = try count == 1 ? [] : (0..<count).map { _ in try FrameErrors() }
        var reports = [Comparison]()
        var contents: [String: Any] = ["schema": 2]
        var single = Data()
        for k in 0..<count {
            try Task.checkCancellation()
            let (x, y, title, key) = pairs[k]
            let phase = count == 1 ? "" : title
            await progress(phase, -1, 0, Double(k) / Double(count))
            let (result, raw) = try await analyze(inputs[x], inputs[y], worker: Process(), tools: tools, errors: count == 1 ? nil : logs[k]) { done, total in
                let proportion = total > 0 ? Double(done) / Double(total) : 1.0
                await progress(phase, done, total, (Double(k) + proportion) / Double(count))
            }
            reports.append(result)
            if count == 1 { single = raw }
            else { contents[key] = try JSONSerialization.jsonObject(with: raw) }
        }
        try Task.checkCancellation()
        guard try inputs.map(Snapshot.init) == snapshots else {
            throw Failure(text: "An export changed during comparison. Wait for all exports to finish.")
        }
        let frameReview = try count == 1 ? nil : FrameErrors.measure(logs)
        if let frameReview {
            contents["frameReview"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(frameReview))
        }
        let bytes = count == 1 ? single : try JSONSerialization.data(withJSONObject: contents, options: [.prettyPrinted, .sortedKeys])
        return ComparisonRun(primary: reports[0], baseline: count == 1 ? nil : reports[1],
                             secondary: count == 1 ? nil : reports[2], frameReview: frameReview, data: bytes)
    }
}
