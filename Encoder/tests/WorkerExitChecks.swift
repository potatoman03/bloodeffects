import Foundation

@main struct WorkerExitChecks {
    static func exercise(_ i: Int) async throws {
        let p = Process(), pipe = Pipe()
        let expected = Int32(i % 61)
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        let delay = i % 7 == 0 ? "exec 1>&- 2>&-; /bin/sleep 0.015; " : ""
        p.arguments = ["-c", "echo complete; " + delay + "exit " + String(expected)]
        p.standardOutput = pipe
        p.standardError = pipe
        p.standardInput = FileHandle.nullDevice
        let completion = try WorkerExit(start: p)
        var lines = 0
        for try await line in pipe.fileHandleForReading.bytes.lines {
            precondition(line == "complete")
            lines += 1
            await Task.yield()
        }
        if i % 5 == 0 { try await Task.sleep(nanoseconds: 2_000_000) }
        let status = try await completion.value()
        precondition(lines == 1 && status == expected && !p.isRunning)
    }
    static func main() async throws {
        let missing = Process()
        missing.executableURL = URL(fileURLWithPath: "/dev/null/absent")
        do {
            _ = try WorkerExit(start: missing)
            fatalError("Missing executable launched")
        } catch { precondition(!missing.isRunning) }
        for start in stride(from: 0, to: 360, by: 6) {
            try await withThrowingTaskGroup(of: Void.self) { group in
                for n in start..<(start + 6) { group.addTask { try await exercise(n) } }
                try await group.waitForAll()
            }
        }
        let stopped = Process()
        stopped.executableURL = URL(fileURLWithPath: "/bin/sleep")
        stopped.arguments = ["2"]
        let completion = try WorkerExit(start: stopped)
        stopped.terminate()
        let code = try await completion.value()
        precondition(code != 0 && !stopped.isRunning)
        print("360 concurrent worker launches checked, including early pipe close, delayed reads, failure to launch and signal exit.")
    }
}
