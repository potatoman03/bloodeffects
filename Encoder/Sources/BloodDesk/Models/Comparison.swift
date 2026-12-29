import Foundation

struct Comparison: Decodable, Sendable {
    let schema: Int
    let exact: Bool
    let video: Pictures
    let audio: Sound

    struct Plane: Decodable, Sendable {
        let name: String
        let changed, maxDifference: Int
    }

    struct Pictures: Decodable, Sendable {
        let width, height, fpsNumerator, fpsDenominator, frames, exactFrames, samples: Int
        let firstChange, lastChange, worstSSIMFrame, largestErrorFrame, peakFrame: Int
        let meanSSIM, minimumSSIM: Double
        let worstFrameSquaredError, squaredError: UInt64
        var rms: Double { sqrt(Double(squaredError) / Double(samples)) }
        let psnrDB: Double?
        let matchingTags: Bool
        let colorTags: [[Int]]
        let planes: [Plane]

        func time(_ frame: Int) -> String {
            let millis = Int((1000.0 * Double(frame) * Double(fpsDenominator) / Double(fpsNumerator)).rounded())
            return String(format: "%d:%02d.%03d", millis / 60_000, millis / 1_000 % 60, millis % 1_000)
        }
        var changed: Int { planes.reduce(0) { $0 + $1.changed } }
        var maxDifference: Int { planes.map(\.maxDifference).max() ?? 0 }
        var headline: String {
            if exactFrames == frames { return "All \(frames.formatted()) frames match pixel for pixel" }
            return "\(exactFrames.formatted()) of \(frames.formatted()) frames match pixel for pixel"
        }
        var review: String {
            if changed == 0 { return "All decoded brightness and color samples are identical." }
            let place = "Frame \(largestErrorFrame.formatted()) at \(time(largestErrorFrame)) has the largest total squared error."
            return "\(changed.formatted()) of \(samples.formatted()) samples differ. \(place) Frames start at zero."
        }
    }

    struct Sound: Decodable, Sendable {
        let status: String
        let tracks: [Int]
        let sampleRate, channels, offsetSamples, changedSamples: Int?
        let lengths, starts: [Int]?
        let presentationOffsetSamples: Int?
        let rmsDifference: [Double]?
        let correlation, alignedCorrelation: [Double]?
        var summary: String {
            switch status {
            case "silent": return "Neither file has an audio track."
            case "identical": return "Decoded AAC samples and timing match."
            case "missingTrack": return "One file is missing its audio track."
            case "unsupported": return "Audio needs one mono or stereo AAC track on a whole-sample grid per file, with equal channel layouts and sample rates."
            default:
                let header = status == "timing" ? "Audio duration or start time differs." : "The decoded AAC waveforms differ."
                guard let offsetSamples = presentationOffsetSamples, let sampleRate, sampleRate > 0 else {
                    return header + " No reliable time offset was found."
                }
                if offsetSamples == 0 { return header + " No displacement was detected in the waveform check." }
                let ms = String(format: "%.2f", 1000.0 * Double(abs(offsetSamples)) / Double(sampleRate))
                let lead = offsetSamples < 0 ? "earlier" : "later"
                return header + " The candidate waveform appears \(ms) ms \(lead) (\(abs(offsetSamples)) samples). Check AAC priming and sync."
            }
        }
        var details: String? {
            guard let correlation, status == "different" || status == "timing" else { return nil }
            func describe(_ values: [Double]) -> String {
                values.map { String(format: "%.5f", $0) }.joined(separator: " / ")
            }
            var text = "Channel correlation \(describe(correlation))"
            if let lengths, lengths.count == 2, lengths[0] != lengths[1] {
                text += " · \(lengths[0].formatted()) and \(lengths[1].formatted()) samples per channel"
            }
            if let offsetSamples, offsetSamples != 0, let alignedCorrelation {
                text += " · After diagnostic alignment \(describe(alignedCorrelation))"
            }
            return text
        }
    }
}

/// A direct measurement plus an optional independent repeat from the same
/// renderer. No fixed threshold or silent time alignment enters the result.
struct ComparisonRun: Sendable {
    let primary: Comparison
    let baseline: Comparison?
    let secondary: Comparison?
    let frameReview: ReferenceFrames?
    let data: Data

    var interpretation: String? {
        guard let baseline, let secondary else { return nil }
        let a = primary.video
        let b = secondary.video
        let r = baseline.video
        if !a.matchingTags || !b.matchingTags || !r.matchingTags {
            return "Review the color tags before interpreting the differences."
        }
        if r.squaredError == 0 {
            if a.squaredError == 0 && b.squaredError == 0 {
                return "All three picture streams are identical."
            }
            return "The reference renders agree on every sample. The candidate has differences beyond that repeat."
        }
        if a.squaredError == 0 || b.squaredError == 0 {
            return "The candidate matches one reference exactly. The two reference renders differ."
        }
        let lower = min(a.squaredError, b.squaredError)
        let upper = max(a.squaredError, b.squaredError)
        let message: String
        if upper <= r.squaredError {
            message = "Both candidate comparisons have at most the reference pair’s RMS error."
        } else if lower > r.squaredError {
            message = "Both candidate comparisons exceed the reference pair’s RMS error."
        } else {
            message = "One candidate comparison exceeds the reference pair’s RMS error."
        }
        let local = max(a.worstFrameSquaredError, b.worstFrameSquaredError) > r.worstFrameSquaredError
        return message + (local ? " The worst frame also warrants review." : " The worst frame stays within the observed range.")
    }
}
