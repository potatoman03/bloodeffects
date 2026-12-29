import Foundation

struct AfterEffectsProblem: LocalizedError, Sendable {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

/// The reader returns data, never commands. Validate the complete composition
/// before the worker can open an output or any unapproved linked movie.
struct AfterEffectsPlan: Sendable {
    struct Part: Sendable {
        let url: URL
        let ranges: String
        let sourceEnd: Int
    }
    let name: String
    let width: Int
    let height: Int
    let rate: Double
    let frames: Int
    let depth: Int
    let parts: [Part]
    var assets: [URL] {
        var seen = Set<URL>()
        return parts.map(\.url).filter { seen.insert($0).inserted }
    }

    init(reply: Data) throws {
        let invalid = AfterEffectsProblem("After Effects returned an incomplete or unsupported edit list.")
        guard !reply.isEmpty, reply.count <= 1_048_576, var text = String(data: reply, encoding: .utf8) else { throw invalid }
        if text.first == "\u{feff}" { text.removeFirst() }
        let lines = text.replacingOccurrences(of: "\r\n", with: "\n")
            .replacingOccurrences(of: "\r", with: "\n").components(separatedBy: "\n")
        if lines.first == "BEBUSY" {
            throw AfterEffectsProblem("The new After Effects process was busy. Use the Fresh command in After Effects instead.")
        }
        if lines.first == "BEERROR" && lines.count == 2, let detail = lines[1].removingPercentEncoding {
            throw AfterEffectsProblem(String(detail.prefix(700)))
        }
        func number(_ item: String, limit: Int) -> Int? {
            guard !item.isEmpty, item.utf8.allSatisfy({ (48...57).contains($0) }),
                  let n = Int(item), (0...limit).contains(n) else { return nil }
            return n
        }
        guard lines.count >= 10, lines[0] == "BEPLAN2",
              let title = lines[1].removingPercentEncoding, !title.isEmpty,
              let x = number(lines[2], limit: 16384), let y = number(lines[3], limit: 16384),
              x > 0, y > 0, x % 2 == 0, y % 2 == 0,
              let fps = Double(lines[4]), fps.isFinite, fps > 0, fps <= 240,
              let total = number(lines[5], limit: Int(Int32.max)), total > 0,
              let count = number(lines[6], limit: 4000), count > 0, lines.count == 8 + 2 * count,
              let bpc = number(lines[7], limit: 32), [8,16,32].contains(bpc) else { throw invalid }
        depth = bpc
        var chunks = [Part]()
        var observed = 0
        var bytes = 0
        for i in 0..<count {
            guard let path = lines[8+i*2].removingPercentEncoding, path.hasPrefix("/"), !path.contains("\0"),
                  !path.contains("\r"), !path.contains("\n"), path.utf8.count <= 4096 else { throw invalid }
            let file = URL(fileURLWithPath: path, isDirectory: false).standardizedFileURL
            guard ["mp4","mov","m4v"].contains(file.pathExtension.lowercased()) else {
                throw AfterEffectsProblem("Use MP4, M4V or MOV footage with the saved project reader.")
            }
            let list = lines[9+i*2]
            bytes += list.utf8.count + file.path.utf8.count + 2
            guard bytes <= 100_000 else { throw AfterEffectsProblem("Split this project into shorter compositions.") }
            var last = 0
            for item in list.components(separatedBy: ",") {
                let fields = item.components(separatedBy: ":")
                guard fields.count == 2 || (fields.count == 3 && ["mirror","vflip","rotate180"].contains(fields[2])),
                      let begin = number(fields[0], limit: Int(Int32.max)),
                      let end = number(fields[1], limit: Int(Int32.max)), end > begin else { throw invalid }
                observed += end - begin
                guard observed <= total else { throw invalid }
                last = max(last, end)
            }
            chunks.append(Part(url: file, ranges: list, sourceEnd: last))
        }
        guard observed == total else { throw invalid }
        name = title
        width = x
        height = y
        rate = fps
        frames = total
        parts = chunks
    }

    func checkMedia(_ text: String, for file: URL) throws {
        let fields = text.split(whereSeparator: \.isWhitespace)
        let values = fields.compactMap { Int($0) }
        guard fields.count == 6 && values.count == 6, values[0] == width, values[1] == height,
              values[2] > 0, values[3] > 0, abs(Double(values[2])/Double(values[3]) - rate) < 0.0001,
              let end = parts.filter({ $0.url == file }).map(\.sourceEnd).max(), values[4] >= end else {
            throw AfterEffectsProblem("The resolution, timing or length of " + file.lastPathComponent + " does not match the composition.")
        }
    }

    static func compatible(_ profile: H264Profile) -> Bool {
        [.ae192,.aeSound,.main192,.main320,.parallel192,.parallel320].contains(profile)
    }
    func arguments(result: URL, rate: Int, profile: H264Profile, approved: [URL]) throws -> [String] {
        if profile.picturePreset == .ae192 && depth != 8 {
            throw AfterEffectsProblem("Match After Effects requires an 8 bpc project. Use the Adobe render queue for higher bit depths.")
        }
        if profile.picturePreset == .pr320 {
            throw AfterEffectsProblem("Select Match After Effects for an After Effects project.")
        }
        guard Set(assets) == Set(approved.map(\.standardizedFileURL)), Self.compatible(profile),
              let tune = profile.argument, (1...500).contains(rate) else {
            throw AfterEffectsProblem("Select all original movies and a fresh H.264 profile.")
        }
        if parts.count == 1 {
            return ["h264", parts[0].url.path, result.path, String(rate), parts[0].ranges, tune]
        }
        return ["assemble", "h264+"+tune, result.path, String(rate)] + parts.flatMap { [$0.url.path,$0.ranges] }
    }
}
