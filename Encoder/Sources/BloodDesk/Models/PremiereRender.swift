import Foundation

struct PremiereSequence: Decodable, Identifiable {
    let name: String
    let id: String
}

enum PremiereRender: String, CaseIterable, Identifiable {
    case automatic = "auto"
    case render, fast, match, reuse, parallel, cbr
    var id: String { rawValue }
    var name: String {
        switch self {
        case .automatic: "Automatic"
        case .render: "Render with effects"
        case .fast: "Fast cuts"
        case .match: "Match cuts"
        case .reuse: "Reuse original video"
        case .parallel: "Parallel with effects"
        case .cbr: "Constant bitrate"
        }
    }
    var detail: String {
        switch self {
        case .automatic: "Use low-memory Match for verified cuts. Render effects and other edits through Premiere."
        case .render: "Use Premiere to render effects, motion, transitions and edits. Encodes progressive 8-bit Rec.709 H.264."
        case .fast: "Re-encodes supported straight cuts with hardware and CPU workers. Pictures differ from Adobe. For effects, use Render with effects."
        case .match: "Straight cuts only. Re-encodes eligible footage using the Premiere picture settings. For effects, use Render with effects."
        case .reuse: "Copies compatible H.264 pictures at independent cuts. The original bitrate is preserved. No effects or color changes."
        case .parallel: "Renders the effects in Premiere and encodes with the CPU. Pictures differ from Adobe. Check quality with Compare."
        case .cbr: "Renders the saved sequence using a constant video bitrate. Requires Apple hardware support."
        }
    }
}
enum PremiereSound: String, CaseIterable, Identifiable {
    case adobe, local, silent
    var id: String { rawValue }
    var name: String {
        switch self {
        case .adobe: "Adobe AAC · stereo"
        case .local: "Apple AAC"
        case .silent: "Video only"
        }
    }
    var detail: String {
        switch self {
        case .adobe: "Checks the 48 kHz stereo mix and retries audio once if silent. For an intentionally silent movie, choose Video only."
        case .local: "Keeps local audio timing. AAC samples can differ from Adobe."
        case .silent: "Exports the pictures without an audio track."
        }
    }
}

/// Display the path the native exporter actually took. The summary is
/// informational and is only used after a successful exclusive publish.
struct PremiereResult {
    let selected: PremiereRender?
    let frames: Int
    let recovered: Bool

    init?(_ line: String) {
        let parts = line.split(separator: " ")
        guard parts.count == 5, parts[0] == "Premiere", parts[1] == "result",
              let count = Int(parts[4]), (1...100_000_000).contains(count),
              ["signal", "recovered", "silent"].contains(parts[3]) else { return nil }
        let video = PremiereRender(rawValue: String(parts[2]))
        guard video != .automatic && (video != nil || parts[2] == "unknown") else { return nil }
        selected = video
        frames = count
        recovered = parts[3] == "recovered"
    }

    func summary(requested: PremiereRender, sound: PremiereSound) -> String {
        let route = selected?.name ?? requested.name
        let label = requested == .automatic && selected != nil ? route + " (automatic)" : route
        let audio = sound.name + (recovered ? " · audio recovered" : "")
        return "\(frames.formatted()) frames · " + label + " · " + audio
    }
}
