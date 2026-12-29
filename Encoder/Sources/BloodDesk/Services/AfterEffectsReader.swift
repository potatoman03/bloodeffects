import Foundation

enum AfterEffectsReader {
    private static func idle() throws -> Bool {
        let query = Process()
        query.executableURL = URL(fileURLWithPath: "/usr/bin/pgrep")
        query.arguments = ["-x", "After Effects|aerender|aerendercore|After Effects Render Engine"]
        query.standardInput = FileHandle.nullDevice
        query.standardOutput = FileHandle.nullDevice
        query.standardError = FileHandle.nullDevice
        try query.run()
        query.waitUntilExit()
        return query.terminationStatus == 1
    }

    private static func send(_ script: String, to app: Process, timeout: TimeInterval) throws {
        guard app.isRunning, app.processIdentifier > 1 else {
            throw AfterEffectsProblem("The background After Effects reader exited.")
        }
        // 'misc' / 'dosc' is After Effects' DoScript Apple event. Address the
        // child process directly. Never send a command to the foreground app.
        let target = NSAppleEventDescriptor(processIdentifier: app.processIdentifier)
        let event = NSAppleEventDescriptor(eventClass: 0x6d697363, eventID: 0x646f7363, targetDescriptor: target,
                                           returnID: -1, transactionID: 0)
        event.setParam(NSAppleEventDescriptor(string: script), forKeyword: 0x2d2d2d2d)
        let answer = try event.sendEvent(options: [.waitForReply,.neverInteract,.dontRecord], timeout: timeout)
        if let code = answer.paramDescriptor(forKeyword: 0x6572726e)?.int32Value, code != 0 {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(code))
        }
    }

    private static func quoted(_ url: URL) throws -> String {
        let plain = CharacterSet(charactersIn: "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")
        guard let escaped = url.path.addingPercentEncoding(withAllowedCharacters: plain) else {
            throw AfterEffectsProblem("After Effects cannot read this file name.")
        }
        return "decodeURIComponent('" + escaped + "')"
    }

    static func load(_ selected: URL) throws -> AfterEffectsPlan {
        let bundle = URL(fileURLWithPath: "/Applications/Adobe After Effects 2027/Adobe After Effects 2027.app", isDirectory: true)
        guard let script = Bundle.main.url(forResource: "ReadProject", withExtension: "jsx") else {
            throw AfterEffectsProblem("The application is missing the After Effects reader.")
        }
        return try read(selected, bundle: bundle, script: script)
    }

    #if BLOOD_READER_TEST
    static func fixture(_ selected: URL, bundle: URL, script: URL) throws -> AfterEffectsPlan {
        try read(selected, bundle: bundle, script: script)
    }
    #endif

    private static func read(_ selected: URL, bundle: URL, script: URL) throws -> AfterEffectsPlan {
        guard selected.isFileURL, selected.pathExtension.lowercased() == "aep",
              try selected.resourceValues(forKeys:[.isRegularFileKey]).isRegularFile == true else {
            throw AfterEffectsProblem("Select a saved After Effects project.")
        }
        // ExtendScript may decode percent sequences again inside app.open.
        // Reject ambiguous paths before starting the external application.
        guard !selected.path.contains("%") else {
            throw AfterEffectsProblem("After Effects cannot reliably open a project with % in its path from a script. Open it in After Effects and use the Fresh command.")
        }
        let header = try FileHandle(forReadingFrom: selected)
        let bytes = try header.read(upToCount: 12) ?? Data()
        try header.close()
        guard bytes.count == 12, bytes.prefix(4) == Data("RIFX".utf8), bytes.suffix(4) == Data("Egg!".utf8) else {
            throw AfterEffectsProblem("This is not a supported After Effects project.")
        }
        let binary = bundle.appendingPathComponent("Contents/MacOS/After Effects")
        guard let host = Bundle(url: bundle), host.bundleIdentifier == "com.adobe.AfterEffects.application",
              host.executableURL?.standardizedFileURL.path == binary.standardizedFileURL.path,
              (host.infoDictionary?["CFBundleShortVersionString"] as? String)?.hasPrefix("27.") == true,
              FileManager.default.isExecutableFile(atPath: binary.path) else {
            throw AfterEffectsProblem("Install After Effects 2027 in Applications or use the Fresh command in After Effects.")
        }
        let fm = FileManager.default
        let folder = fm.temporaryDirectory.appendingPathComponent("BloodRead-" + UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: folder, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        defer { try? fm.removeItem(at: folder) }
        let reply = folder.appendingPathComponent("Reply.txt")
        let template = try String(contentsOf: script, encoding: .utf8)
        guard template.components(separatedBy: "@@input@@").count == 2,
              template.components(separatedBy: "@@reply@@").count == 2 else {
            throw AfterEffectsProblem("The reader template is damaged.")
        }
        let command = try template.replacingOccurrences(of: "@@input@@", with: quoted(selected))
            .replacingOccurrences(of: "@@reply@@", with: quoted(reply))
        guard try idle() else {
            throw AfterEffectsProblem("After Effects is already running. Use its Fresh command or quit it before opening the saved project here.")
        }
        try Task.checkCancellation()
        let app = Process()
        app.executableURL = binary
        app.arguments = ["-m","-noui"]
        app.standardInput = FileHandle.nullDevice
        app.standardOutput = FileHandle.nullDevice
        app.standardError = FileHandle.nullDevice
        try app.run()
        var busy = false
        defer {
            if !busy, app.isRunning {
                let quit = "if(!app.project||(!app.project.file&&!app.project.dirty&&!app.project.numItems&&!app.project.renderQueue.numItems))app.quit();"
                try? send(quit, to: app, timeout: 3)
                for _ in 0..<50 where app.isRunning { Thread.sleep(forTimeInterval: 0.04) }
                if app.isRunning { app.terminate() }
            }
        }
        // A cold launch can spend tens of seconds discovering plug-ins before
        // the child can accept a script. Retry only while the PID is still ours
        // and no reply has been created. A ready child is used immediately.
        let launchDeadline = ProcessInfo.processInfo.systemUptime + 120
        while ProcessInfo.processInfo.systemUptime < launchDeadline {
            try Task.checkCancellation()
            Thread.sleep(forTimeInterval: 0.25)
            do {
                try send(command, to: app, timeout: 90)
            } catch let error as NSError {
                if [-600,-1708].contains(error.code), !fm.fileExists(atPath: reply.path) { continue }
                if error.code == -1743 {
                    throw AfterEffectsProblem("macOS denied Automation access to After Effects. Allow it in Privacy & Security or export inside After Effects.")
                }
                throw error
            }
            guard let info = try? reply.resourceValues(forKeys: [.fileSizeKey,.isRegularFileKey,.isSymbolicLinkKey]),
                  info.isRegularFile == true, info.isSymbolicLink != true, let length = info.fileSize,
                  length > 0, length <= 1_048_576 else {
                throw AfterEffectsProblem("No edit list was returned. Check the After Effects scripting permission for writing files.")
            }
            let response = try Data(contentsOf: reply)
            busy = String(data: response, encoding: .utf8)?.trimmingCharacters(in: CharacterSet(charactersIn: "\u{feff}")) == "BEBUSY"
            try Task.checkCancellation()
            return try AfterEffectsPlan(reply: response)
        }
        throw AfterEffectsProblem("After Effects did not start in time. Open the project there and try the Fresh command.")
    }
}
