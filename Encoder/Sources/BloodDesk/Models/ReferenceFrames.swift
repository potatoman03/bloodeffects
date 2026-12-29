import Foundation
import Darwin

/// Per-frame sums of squared Y, Cb and Cr differences. Each comparison
/// uses the original presentation grid. The measure is monotonic in RMS
/// because all three frames have the same dimensions and sample counts.
struct ReferenceFrames: Codable, Sendable {
    var frames = 0
    var referenceAgrees = 0
    var changedOnStableFrame = 0
    var firstStableChange: Int?
    var matchesEither = 0
    var withinBoth = 0
    var exceedsOne = 0
    var exceedsBoth = 0
    var firstBeyondBoth: Int?
    var largestExcessFrame: Int?
    var largestExcess: UInt64 = 0

    mutating func add(_ a: UInt64, _ b: UInt64, _ repeatError: UInt64) throws {
        // d(A,B)=0 implies the errors relative to C must be identical.
        guard (repeatError != 0 || a == b), (a != 0 || b == repeatError),
              (b != 0 || a == repeatError) else {
            throw CompareMovies.Failure(text: "The decoded frames changed between comparison passes.")
        }
        if repeatError == 0 {
            referenceAgrees += 1
            if a != 0 {
                changedOnStableFrame += 1
                if firstStableChange == nil { firstStableChange = frames }
            }
        }
        let low = min(a, b)
        if low == 0 {
            matchesEither += 1
        } else if low > repeatError {
            exceedsBoth += 1
            if firstBeyondBoth == nil { firstBeyondBoth = frames }
            if low - repeatError > largestExcess {
                largestExcessFrame = frames
                largestExcess = low - repeatError
            }
        } else if max(a, b) > repeatError {
            exceedsOne += 1
        } else {
            withinBoth += 1
        }
        frames += 1
    }

    func summary(_ v: Comparison.Pictures) -> String {
        var lines = ["The candidate matches at least one reference on \(matchesEither.formatted()) of \(frames.formatted()) frames."]
        if referenceAgrees > 0 {
            lines.append("Of \(referenceAgrees.formatted()) frames where the references agree, \(changedOnStableFrame.formatted()) differ in the candidate.")
        }
        if exceedsBoth > 0, let first = firstBeyondBoth, let most = largestExcessFrame {
            lines.append("On \(exceedsBoth.formatted()) frames, both candidate errors exceed the difference between the references at that frame. Review \(v.time(first)) first. The largest excess is at \(v.time(most)).")
        }
        if exceedsOne > 0 {
            lines.append("On \(exceedsOne.formatted()) frames, only one comparison exceeds the local reference difference.")
        }
        if withinBoth > 0 {
            lines.append("On \(withinBoth.formatted()) other frames, both differences stay within the observed reference variation.")
        }
        return lines.joined(separator: " ")
    }
}

/// The temporary stream is anonymous and holds eight bytes per frame.
/// No images, media pathnames or audio samples are written to this file.
final class FrameErrors {
    private let file: UnsafeMutablePointer<FILE>
    private var count = 0
    private var sum: UInt64 = 0

    init() throws {
        guard let file = tmpfile() else {
            throw CompareMovies.Failure(text: "Could not create a temporary comparison file.")
        }
        self.file = file
        _ = fcntl(fileno(file), F_SETFD, FD_CLOEXEC)
    }
    deinit { fclose(file) }

    func record(_ index: Int, _ value: UInt64) throws {
        var v = value
        guard index == count, sum <= UInt64.max - value, fwrite(&v, 8, 1, file) == 1 else {
            throw CompareMovies.Failure(text: "Could not record the frame error. Check free space.")
        }
        sum += value
        count += 1
    }

    func prepare(_ pictures: Comparison.Pictures) throws {
        guard pictures.frames == count, pictures.squaredError == sum,
              fflush(file) == 0, fseek(file, 0, SEEK_SET) == 0 else {
            throw CompareMovies.Failure(text: "The frame comparison was incomplete.")
        }
    }

    private func read() throws -> UInt64 {
        var v: UInt64 = 0
        guard fread(&v, 8, 1, file) == 1 else {
            throw CompareMovies.Failure(text: "Could not read the frame comparison.")
        }
        return v
    }

    static func measure(_ logs: [FrameErrors]) throws -> ReferenceFrames {
        guard logs.count == 3, let n = logs.first?.count, n > 0, logs.allSatisfy({ $0.count == n }) else {
            throw CompareMovies.Failure(text: "The frame counts differ.")
        }
        var result = ReferenceFrames()
        for i in 0..<n {
            if i % 1024 == 0 { try Task.checkCancellation() }
            try result.add(logs[0].read(), logs[2].read(), logs[1].read())
        }
        return result
    }
}
