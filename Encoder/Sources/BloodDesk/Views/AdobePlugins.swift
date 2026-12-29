import AppKit
import SwiftUI

/// The desktop queue always stages its own signed, bundled exporter.
/// Installation only adds the format to the user's Adobe menus.
struct AdobePlugins: View {
    @Environment(\.dismiss) private var dismiss
    @State private var issue = ""
    @State private var status = ""
    private let name = "Blood Render H.264.bundle"
    private var folder: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Adobe/Common/Plug-ins/7.0/MediaCore", isDirectory: true)
    }
    private var source: URL { Bundle.main.resourceURL!.appendingPathComponent("Exporters/" + name) }
    private var destination: URL { folder.appendingPathComponent(name) }
    private func refresh() {
        guard FileManager.default.fileExists(atPath: destination.path) else { status = ""; return }
        let plist = destination.appendingPathComponent("Contents/Info.plist")
        guard let data = try? Data(contentsOf: plist),
              let obj = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String:Any],
              obj["CFBundleIdentifier"] as? String == "local.bloodencoder.render",
              let version = obj["CFBundleShortVersionString"] as? String else {
            status = "A file already exists with this name."
            return
        }
        status = "Installed for this user · " + version
    }
    private func install() {
        let fm = FileManager.default
        do {
            issue = ""
            try fm.createDirectory(at: folder, withIntermediateDirectories: true)
            let stage = folder.appendingPathComponent(".blood-" + UUID().uuidString)
            try fm.createDirectory(at: stage, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
            defer { try? fm.removeItem(at: stage) }
            let copy = stage.appendingPathComponent(name)
            try fm.copyItem(at: source, to: copy)
            let check = Process()
            check.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
            check.arguments = ["--verify","--strict","--deep",copy.path]
            try check.run()
            check.waitUntilExit()
            guard check.terminationStatus == 0 else {
                issue = "The exporter failed signature verification. Rebuild the app before installing."
                return
            }
            guard renamex_np(copy.path, destination.path, UInt32(RENAME_EXCL)) == 0 else {
                throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
            }
        } catch { issue = error.localizedDescription }
        refresh()
    }
    var body: some View {
        VStack(alignment: .leading, spacing: 15) {
            Label("Blood Render H.264", systemImage:"puzzlepiece.extension").font(.title2.bold())
            Text("You can already export saved Premiere projects from the Premiere tab. Install the plug-in to choose this format inside Premiere Pro or Media Encoder as well.")
            Divider()
            Text("Premiere Pro 2027").font(.headline)
            Text("Restart Premiere after installation. In Export, choose Blood Render H.264 under Format. Keep Video mode on Automatic for the closest match. Fast cuts trades picture accuracy for speed. For Adobe stereo AAC, quit Media Encoder and enable Match stereo AAC in the Audio tab.")
            Text("The plug-in is available to Adobe apps on this account. Existing plug-ins stay in place. To uninstall, quit the Adobe apps and remove just this bundle from MediaCore.")
                .foregroundStyle(.secondary)
            Text(folder.path).font(.callout).textSelection(.enabled).foregroundStyle(.secondary)
            Divider()
            if !issue.isEmpty { Text(issue).font(.callout).foregroundStyle(.orange).textSelection(.enabled) }
            HStack {
                if status.isEmpty {
                    Button("Install for This User", action: install)
                } else {
                    Text(status).font(.callout)
                    Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([destination]) }
                }
                Spacer()
                Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
            }
        }.padding(24).frame(width:590).tint(.pink)
        .onAppear { refresh() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in refresh() }
    }
}
