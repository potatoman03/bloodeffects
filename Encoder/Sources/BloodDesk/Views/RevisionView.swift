import SwiftUI
import AppKit
import UniformTypeIdentifiers

struct RevisionView: View {
    @Binding var revision: Revision

    private func enter(_ label: String, _ value: Binding<String>) -> some View {
        HStack(spacing: 5) {
            Text(label).foregroundStyle(.secondary)
            TextField(label, text: value).textFieldStyle(.roundedBorder)
                .frame(width: 75).labelsHidden().monospacedDigit()
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 14) {
                enter("First frame", $revision.first)
                enter("End (excluded)", $revision.end)
                Picker("Action", selection: $revision.effect) {
                    ForEach(Revision.Effect.allCases) { choice in Text(choice.rawValue).tag(choice) }
                }
                .labelsHidden().frame(maxWidth: 192)
                Spacer(minLength: 0)
            }
            if revision.effect == .replacement {
                HStack {
                    Button("Choose insert…") {
                        let panel = NSOpenPanel()
                        panel.allowedContentTypes = [UTType.movie]
                        panel.message = "Choose a Rec.709 replacement with matching dimensions, frame rate and length. The original sound stays in place."
                        if panel.runModal() == .OK { revision.replacement = panel.url }
                    }
                    Text(revision.replacement?.lastPathComponent ?? "ProRes 422, H.264 or HEVC")
                        .foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
                }
                Toggle("Keep compatible H.264 inserts at their original bitrate", isOn: $revision.keepInsert)
                    .help("Copies compatible inserts on independent frame boundaries. Other inserts are encoded at the chosen rate. Sound always comes from the full master.")
            }
            HStack(spacing: 18) {
                Toggle("Optimize for local playback", isOn: $revision.localPlayback)
                    .help("Update changed samples on an independent APFS copy when supported. Turn this off for streaming or distribution.")
                Toggle("Decode changes on the CPU", isOn: $revision.preferCPU)
                    .help("Can save time for short changes at the cost of a larger working set.")
            }
        }
    }
}
