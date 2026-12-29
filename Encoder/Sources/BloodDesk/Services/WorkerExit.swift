import Foundation

/// Register before launch so even a worker that exits before the first
/// suspension publishes a status. Pipe EOF can precede process termination.
/// A task may resume on a different thread after reading the last line.
struct WorkerExit {
    private let status: AsyncStream<Int32>

    init(start process: Process) throws {
        let pair = AsyncStream<Int32>.makeStream(bufferingPolicy: .bufferingNewest(1))
        status = pair.stream
        let sink = pair.continuation
        process.terminationHandler = { child in
            let value = child.terminationStatus
            sink.yield(child.terminationReason == .exit ? value : 128 + value)
            sink.finish()
        }
        do {
            try process.run()
        } catch {
            process.terminationHandler = nil
            sink.finish()
            throw error
        }
    }

    func value() async throws -> Int32 {
        var iterator = status.makeAsyncIterator()
        guard let code = await iterator.next() else { throw CancellationError() }
        try Task.checkCancellation()
        return code
    }
}
