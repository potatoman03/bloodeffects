import Foundation

enum Mode: String, CaseIterable, Identifiable {
    case premiere = "Premiere"
    case copy = "Source quality"
    case smart = "Smart cut"
    case h264 = "H.264"
    case hevc = "HEVC"
    case revision = "Revise"
    case recut = "Recut"
    var id: String { rawValue }
    var hint: String {
        switch self {
        case .premiere: "Render the full saved sequence through Adobe Media Encoder 2027."
        case .copy: "Copies the source video at its original quality. Each cut must start on an independent frame."
        case .smart: "Copies compatible H.264 video. For cuts between keyframes, it re-encodes the pictures before the next keyframe. Audio may be re-encoded."
        case .h264, .hevc: "Encodes to 8-bit SDR. Supports H.264, HEVC and tagged Rec.709 ProRes 422 input."
        case .recut: "Reorder a previous H.264 export. Select the original movie or a single-source Premiere project, then the delivery with its saved edit map."
        case .revision: "One compatible H.264 master. Count from frame 0. Original audio stays intact. Only new pictures use the target bitrate."
        }
    }
    var argument: String {
        switch self { case .premiere: "premiere"; case .copy: "cut"; case .smart: "smart"; case .h264: "h264"; case .hevc: "hevc"; case .revision: "revise"; case .recut: "recut" }
    }
}
struct ExportJob: Identifiable {
    let id = UUID()
    let source: URL
    var selection: MarkedSequence? = nil
    var result: URL?
    var report: FrameReport?
    var premiereReport: String?
    var peakBytes: UInt64?
    var status: Status = .pending
    var message = ""
    var progress: Double = 0
    var start: Date?
    enum Status: String { case pending = "Queued", working = "Exporting", failed = "Stopped", done = "Done" }
}

enum H264Profile: String, CaseIterable, Identifiable {
    case ae192 = "Match After Effects"
    case pr320 = "Match Premiere"
    case aeSound = "Match After Effects with Adobe AAC"
    case prSound = "Match Premiere with Adobe AAC"
    case adaptive = "High · Adaptive"
    case cbr = "High · Constant"
    case quality = "High · Quality"
    case main192 = "Main · AAC 192 kbps"
    case main320 = "Main · AAC 320 kbps"
    case parallel192 = "Parallel · AAC 192 kbps"
    case parallel320 = "Parallel · AAC 320 kbps"
    case cpu192 = "CPU · AAC 192 kbps"
    case cpu320 = "CPU · AAC 320 kbps"
    var id: String { rawValue }
    var argument: String? {
        switch self {
        case .ae192: "ae192"
        case .pr320: "pr320"
        case .aeSound: "ae-ame"
        case .prSound: "pr-ame"
        case .adaptive: nil
        case .quality: "quality"
        case .cbr: "cbr"
        case .main192: "main192"
        case .main320: "main320"
        case .parallel192: "parallel192"
        case .parallel320: "parallel320"
        case .cpu192: "cpu192"
        case .cpu320: "cpu320"
        }
    }
    var supportsMap: Bool { self == .main192 || self == .main320 }
    var bitrate: Int? {
        switch self {
        case .ae192, .aeSound, .main192, .parallel192, .cpu192: 15
        case .pr320, .prSound, .main320, .parallel320, .cpu320: 76
        default: nil
        }
    }
    var adobeSound: Bool { self == .aeSound || self == .prSound }
    var picturePreset: H264Profile {
        switch self {
        case .aeSound: .ae192
        case .prSound: .pr320
        default: self
        }
    }
    func sound(_ enabled: Bool) -> H264Profile {
        switch picturePreset {
        case .ae192: enabled ? .aeSound : .ae192
        case .pr320: enabled ? .prSound : .pr320
        default: self
        }
    }
    var matching: Bool { picturePreset == .ae192 || picturePreset == .pr320 }
    var guidance: String {
        if matching {
            let target = picturePreset == .ae192 ? "8-bit After Effects · AAC 192" : "SDR Premiere · AAC 320"
            if adobeSound {
                return target + " kbps. Uses a separate Media Encoder 2027 session for sound only. Quit Media Encoder first. Adobe AAC can shift playback by about 21 ms."
            }
            return target + " kbps. Match the reference bitrate on progressive 8-bit Rec.709 4:2:0 H.264 or HEVC. Local AAC keeps source timing."
        }
        if self == .parallel192 || self == .parallel320 {
            return "Encodes every frame. Use progressive Rec.709 footage in 8-bit H.264 or HEVC with closed groups, or tagged ProRes 422. Main uses less memory."
        }
        if self == .cpu192 || self == .cpu320 {
            return "Encodes every frame with the CPU. Uses Apple hardware to decode the source and 48 kHz stereo AAC for audio."
        }
        if supportsMap {
            return "Main uses a constant video bitrate and 48 kHz stereo AAC. It treats missing primaries and transfer tags as Rec. 709."
        }
        return "Encodes to 8-bit SDR. Supports tagged ProRes 422. Converts linear PCM to AAC."
    }
}
