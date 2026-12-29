import SwiftUI
import AppKit
import UniformTypeIdentifiers

struct ComparisonView: View {
    @Environment(\.dismiss) private var dismiss
    @State private var reference: URL?
    @State private var candidate: URL?
    @State private var repeatExport: URL?
    @State private var run: ComparisonRun?
    private enum Slot: String {
        case reference = "Reference", candidate = "Candidate", second = "Repeat"
    }
    @State private var task: Task<Void, Never>?
    @State private var label = ""
    @State private var error = ""
    @State private var fraction = 0.0

    init(candidate: URL?) { _candidate = State(initialValue: candidate) }

    private var active: Bool { task != nil }

    private func select(_ slot: Slot) {
        let panel = NSOpenPanel()
        panel.title = slot == .second ? "Choose a second export from the reference renderer" :
            "Choose the \(slot.rawValue.lowercased()) export"
        panel.allowedContentTypes = [.mpeg4Movie, .quickTimeMovie, UTType(filenameExtension: "m4v") ?? .movie]
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url?.standardizedFileURL else { return }
        switch slot {
        case .reference: reference = url
        case .candidate: candidate = url
        case .second: repeatExport = url
        }
        run = nil
        error = ""
    }

    private func start() {
        guard let reference, let candidate, !active else { return }
        error = ""
        fraction = 0
        label = "Checking the timelines…"
        let repeatExport = repeatExport
        task = Task { @MainActor in
            defer { task = nil }
            do {
                let finished = try await CompareMovies.run(reference: reference, candidate: candidate, repeatExport: repeatExport) { part, done, total, value in
                    await MainActor.run {
                        let progress = done < 0 ? "Checking timelines…" : total == 0 ? "Comparing audio…" :
                            "\(done.formatted()) of \(total.formatted()) frames"
                        label = part.isEmpty ? progress : part + "  ·  " + progress
                        fraction = value
                    }
                }
                try Task.checkCancellation()
                run = finished
            } catch {
                self.error = Task.isCancelled ? "Comparison stopped." : error.localizedDescription
            }
        }
    }

    private func save() {
        guard let json = run?.data else { return }
        let sheet = NSSavePanel()
        sheet.title = "Save comparison report"
        sheet.allowedContentTypes = [.json]
        sheet.nameFieldStringValue = "Export comparison.json"
        guard sheet.runModal() == .OK, let url = sheet.url else { return }
        do { try json.write(to: url, options: .atomic) }
        catch { self.error = error.localizedDescription }
    }

    private func chooser(_ slot: Slot, _ file: URL?) -> some View {
        let title = slot.rawValue
        return HStack(spacing: 12) {
            Text(title).foregroundStyle(.secondary).frame(width: 82, alignment: .leading)
            Text(file?.lastPathComponent ?? "Choose a movie")
                .fontWeight(.medium).lineLimit(1).truncationMode(.middle)
                .help(file?.path ?? "Select an export to compare")
            Spacer(minLength: 8)
            if slot == .second {
                Button("Remove") { repeatExport = nil; run = nil; error = "" }
                    .disabled(active)
            }
            Button("Choose…") { select(slot) }
                .accessibilityLabel("Choose \(title.lowercased()) export").disabled(active)
        }
    }

    @ViewBuilder private func results(_ r: Comparison) -> some View {
        let v = r.video
        VStack(alignment: .leading, spacing: 8) {
            Label(v.headline, systemImage: v.exactFrames == v.frames && v.matchingTags ? "checkmark.circle" : "viewfinder")
                .font(.headline)
            Text("\(v.width) × \(v.height)  ·  \(String(format: "%.3f", Double(v.fpsNumerator) / Double(v.fpsDenominator))) fps  ·  Every frame time matched")
                .font(.callout).foregroundStyle(.secondary)
            Text(v.review).fixedSize(horizontal: false, vertical: true)
            if !v.matchingTags {
                Label("Color tags differ. These samples may look different in a player.", systemImage: "exclamationmark.triangle")
                    .foregroundStyle(.orange)
            }
            HStack(spacing: 22) {
                metric("Mean SSIM", String(format: "%.6f", v.meanSSIM))
                metric("Lowest SSIM", String(format: "%.6f", v.minimumSSIM))
                metric("Peak change", "\(v.maxDifference) / 255")
                metric("PSNR", v.psnrDB.map { String(format: "%.2f dB", $0) } ?? "∞")
            }
            .padding(.vertical, 5)
            if v.changed > 0 {
                Text(v.planes.map { "\($0.name)  \($0.changed.formatted())" }.joined(separator: "    ·    ") + "   changed samples")
                    .font(.callout).foregroundStyle(.secondary)
            }
            Divider()
            Text("Audio").font(.headline)
            Text(r.audio.summary).fixedSize(horizontal: false, vertical: true)
            if let details = r.audio.details {
                Text(details).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }.textSelection(.enabled)
    }

    private func metric(_ label: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            Text(label).font(.caption).foregroundStyle(.secondary)
            Text(value).font(.system(.body, design: .monospaced).weight(.medium))
        }
    }

    private func readings(_ row: String, _ r: Comparison) -> some View {
        GridRow {
            Text(row)
            Text(String(format: "%.6f", r.video.meanSSIM))
            Text(String(format: "%.6f", r.video.rms))
            Text("\(r.video.maxDifference)")
            Text(r.video.exactFrames.formatted())
        }
    }

    @ViewBuilder private func baseline(_ run: ComparisonRun) -> some View {
        if let pair = run.baseline, let second = run.secondary, let meaning = run.interpretation {
            VStack(alignment: .leading, spacing: 7) {
                Divider()
                Text("Reference repeat").font(.headline)
                Grid(alignment: .trailing, horizontalSpacing: 18, verticalSpacing: 4) {
                    GridRow {
                        Text("Pictures").gridColumnAlignment(.leading)
                        Text("SSIM")
                        Text("RMS error")
                        Text("Peak")
                        Text("Exact frames")
                    }.foregroundStyle(.secondary)
                    readings("Reference vs. repeat", pair)
                    readings("Reference vs. candidate", run.primary)
                    readings("Repeat vs. candidate", second)
                }.font(.callout).monospacedDigit()
                Text(meaning).fixedSize(horizontal: false, vertical: true)
                if let local = run.frameReview, pair.video.matchingTags,
                   second.video.matchingTags, run.primary.video.matchingTags {
                    Text("Frame by frame").font(.subheadline.bold())
                    Text(local.summary(run.primary.video)).fixedSize(horizontal: false, vertical: true)
                }
                Text("Reference audio").font(.subheadline.bold())
                Text(pair.audio.summary).fixedSize(horizontal: false, vertical: true)
                Text("Repeat vs. candidate").font(.subheadline.bold())
                Text(second.audio.summary).fixedSize(horizontal: false, vertical: true)
                Text("RMS and peak use 8-bit sample levels. Frame errors use RMS at the same time in all three exports. One pair measures variation for this edit only.")
                    .foregroundStyle(.secondary).font(.callout).fixedSize(horizontal: false, vertical: true)
            }.textSelection(.enabled)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Compare exports").font(.title2.bold())
            Text("Use the same edit and export settings. Blood checks both movies at their original resolution, frame by frame.")
                .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            VStack(spacing: 10) {
                chooser(.reference, reference)
                chooser(.candidate, candidate)
                if repeatExport != nil {
                    chooser(.second, repeatExport)
                } else {
                    HStack {
                        Button("Add reference repeat…") { select(.second) }.buttonStyle(.link).disabled(active)
                        Text("Optional · Measure how much two Adobe renders differ.")
                            .font(.callout).foregroundStyle(.secondary)
                        Spacer()
                    }
                }
            }
            Divider()
            if let run {
                ScrollView {
                    VStack(alignment: .leading, spacing: 12) {
                        results(run.primary)
                        baseline(run)
                    }.frame(maxWidth: .infinity, alignment: .leading).padding(.trailing, 12)
                }.frame(height: min(repeatExport == nil ? 328 : 540, max(212, (NSScreen.main?.visibleFrame.height ?? 844) - 388)))
            } else if active {
                ProgressView(label, value: fraction).monospacedDigit()
            } else {
                Text("Supports progressive SDR H.264 and HEVC in 8-bit 4:2:0 with optional mono or stereo AAC. Reports contain measurements only.")
                    .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            if !error.isEmpty {
                Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
            }
            HStack {
                if run != nil { Button("Save Report…", action: save) }
                Spacer()
                if active {
                    Button("Stop") { task?.cancel() }.keyboardShortcut(.cancelAction)
                } else {
                    Button(run == nil ? "Cancel" : "Done") { dismiss() }.keyboardShortcut(.cancelAction)
                    if run == nil {
                        Button("Compare", action: start).disabled(reference == nil || candidate == nil)
                            .keyboardShortcut(.defaultAction).buttonStyle(.borderedProminent)
                    }
                }
            }
        }
        .padding(24).frame(width: 650).interactiveDismissDisabled(active)
        .onDisappear { task?.cancel() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in task?.cancel() }
    }
}
