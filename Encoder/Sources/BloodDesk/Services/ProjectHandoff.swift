import Foundation

// An external URL may suggest a file name. It cannot supply a directory,
// access a file or start a worker. Only the user can select the project.
enum ProjectHandoff {
    static func suggestedName(_ url: URL) -> String? {
        guard let c = URLComponents(url: url, resolvingAgainstBaseURL: false),
              c.scheme == "bloodencoder", (c.host == "queue" || c.host == "fresh"),
              c.port == nil, c.user == nil, c.password == nil, c.fragment == nil,
              c.path.isEmpty, let query = c.queryItems, query.count == 1,
              query[0].name == "project", let name = query[0].value,
              name.utf8.count <= 1024, name.lowercased().hasSuffix(".prproj"),
              !name.hasPrefix("."), !name.contains("/"), !name.contains("\\"),
              name.rangeOfCharacter(from: .controlCharacters) == nil,
              name.rangeOfCharacter(from: .newlines) == nil else { return nil }
        return name
    }
}

// Suggestions from the marked command apply only to the selected job.
// Keep count and frame clock so a changed saved sequence cannot silently
// export a different interval after the media selection dialog.
struct MarkedSequence: Equatable {
    let project: String
    let first: Int
    let end: Int
    let total: Int
    let step: Int
    var summary: String { "Frames \(first)–\(end - 1) of \(total) · \(end - first) frames" }
    var arguments: [String] {
        ["--timeline", "\(first):\(end)", "--expect-sequence", "\(total):\(step)"]
    }
    static func parse(_ url: URL) -> MarkedSequence? {
        guard var c = URLComponents(url: url, resolvingAgainstBaseURL: false),
              c.host == "marked", let q = c.queryItems, q.count == 5,
              q.map(\.name) == ["project", "first", "end", "total", "step"] else { return nil }
        c.host = "fresh"
        c.queryItems = [q[0]]
        func number(_ item: URLQueryItem) -> Int? {
            guard let s = item.value, s.utf8.count <= 12, let n = Int(s), n >= 0, String(n) == s else { return nil }
            return n
        }
        guard let request = c.url, let name = ProjectHandoff.suggestedName(request),
              let a=number(q[1]), let b=number(q[2]), let n=number(q[3]), let t=number(q[4]),
              a < b, b <= n, b - a < n, n <= 100_000_000, (1...254_016_000_000).contains(t) else { return nil }
        return MarkedSequence(project: name, first: a, end: b, total: n, step: t)
    }
}

struct RangeHandoff: Equatable {
    let clip: String
    let first: Int
    let end: Int
    let total: Int
    static func parse(_ url: URL) -> RangeHandoff? {
        guard let c = URLComponents(url: url, resolvingAgainstBaseURL: false),
              c.scheme == "bloodencoder", c.host == "replace", c.path.isEmpty,
              c.port == nil, c.user == nil, c.password == nil, c.fragment == nil,
              let query = c.queryItems, query.count == 4,
              Set(query.map(\.name)) == ["clip","first","end","total"] else { return nil }
        func field(_ key: String) -> String? { query.first { $0.name == key }?.value }
        func number(_ key: String) -> Int? {
            guard let value = field(key), value.count <= 9, let n = Int(value), String(n) == value else { return nil }
            return n
        }
        guard let name = field("clip"), name.utf8.count < 140,
              !name.contains("\n"), !name.contains("\r"),
              name.range(of: #"^Blood-Insert-[0-9]{1,18}-[0-9]{1,8}\.(mp4|mov|m4v)$"#, options:.regularExpression) != nil,
              let a = number("first"), let b = number("end"), let n = number("total"),
              a >= 0, a < b, b <= n, n <= 100_000_000, b-a < n else { return nil }
        return .init(clip:name, first:a, end:b, total:n)
    }
}
