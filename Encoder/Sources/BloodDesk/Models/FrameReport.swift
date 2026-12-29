import Foundation

/// Sent once on stderr after the worker has published the requested movie.
/// A dependency tail counts toward the encoded total, never toward copies.
struct FrameReport: Equatable {
    let copied: Int
    let encoded: Int
    let tail: Int
    let local: Bool
    let patch: Bool
    var total: Int { copied + encoded }
    init?(_ line: String) {
        let fields=line.split(separator:" ")
        guard fields.count == 5, fields[0] == "frames",
              let original=Int(fields[1]), let changed=Int(fields[2]), let padding=Int(fields[3]),
              (0...100_000_000).contains(original), (0...100_000_000).contains(changed),
              (1...100_000_000).contains(original+changed), (0...changed).contains(padding),
              fields[4]=="mp4" || fields[4]=="patch" || (fields[4]=="clone" && changed==0) else { return nil }
        copied=original
        encoded=changed
        tail=padding
        patch=fields[4]=="patch"
        local=fields[4]=="clone" || patch
    }
    var summary: String {
        let report = copied == 0 ? "\(encoded.formatted()) encoded" :
            encoded == 0 ? "\(copied.formatted()) reused" :
            "\(copied.formatted()) reused · \(encoded.formatted()) encoded"
        return (local ? "APFS · " : "") + report
    }
    var detail: String {
        var text = "\(total.formatted()) video frames · \(copied.formatted()) copied · \(encoded.formatted()) encoded"
        if tail>0 { text += "\n\(tail.formatted()) nearby frames were rebuilt to preserve picture dependencies." }
        if patch { text += "\nA local APFS copy preserves untouched media. Replaced samples were overwritten or cleared." }
        else if local { text += "\nThe new MP4 uses a local APFS clone with a reordered index." }
        return text
    }
}
