import Foundation

struct Revision: Equatable {
    enum Effect: String, CaseIterable, Identifiable {
        case mono = "Black & white"
        case mirror = "Flip horizontally"
        case matte = "2.40:1 matte"
        case replacement = "Replace picture"
        var id: Self { self }
        func value(_ file: URL?) -> String? {
            switch self {
            case .mono: return "mono"
            case .mirror: return "mirror"
            case .matte: return "matte"
            case .replacement:
                guard let file, file.isFileURL else { return nil }
                return "file=" + file.path
            }
        }
    }
    var first = "0"
    var end = "60"
    var effect: Effect = .mono
    var replacement: URL?
    var preferCPU = false
    var keepInsert = false
    var localPlayback = false

    var argument: String? {
        guard let a = Int(first), let b = Int(end), a >= 0, a < b, b <= 100_000_000,
              let effect = effect.value(replacement) else { return nil }
        if self.effect == .replacement && keepInsert, let replacement {
            return "\(a):\(b):keep=" + replacement.path
        }
        return "\(a):\(b):" + effect
    }
}
