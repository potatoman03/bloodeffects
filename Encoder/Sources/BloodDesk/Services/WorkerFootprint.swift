import Darwin
import Foundation

/// Samples only the launched worker and its children. The editor, queue UI
/// and out-of-process hardware services stay outside this measurement.
final class WorkerFootprint {
    private let monitor: Task<UInt64,Never>

    private static func current(_ pid: pid_t) -> UInt64? {
        var info = rusage_info_v4()
        let status = withUnsafeMutablePointer(to: &info) { address in
            address.withMemoryRebound(to: rusage_info_t?.self, capacity: 1) {
                proc_pid_rusage(pid, RUSAGE_INFO_V4, $0)
            }
        }
        return status == 0 ? info.ri_phys_footprint : nil
    }

    static func sample(_ root: pid_t) -> UInt64? {
        guard root>0, var total = current(root) else { return nil }
        // The project adapter can start one child to inspect the source, then
        // replaces itself with the encoder via exec. No global process scan.
        var children = [pid_t](repeating: 0, count: 8)
        let count = children.withUnsafeMutableBytes {
            proc_listchildpids(root, $0.baseAddress, Int32($0.count))
        }
        for child in children.prefix(max(0,Int(count))) where child>0 && child != root {
            total += current(child) ?? 0
        }
        return total
    }

    init(_ pid: pid_t) {
        let initial = Self.sample(pid) ?? 0
        monitor = Task.detached(priority: .utility) {
            var peak = initial
            while !Task.isCancelled, let amount = Self.sample(pid) {
                peak = max(peak, amount)
                do { try await Task.sleep(nanoseconds:25_000_000) } catch { break }
            }
            return peak
        }
    }
    deinit { monitor.cancel() }
    func finish() async -> UInt64? {
        monitor.cancel()
        let value = await monitor.value
        return value>0 ? value:nil
    }
    static func caption(_ bytes: UInt64) -> String {
        let mib = Double(bytes)/1_048_576
        return mib>=1024 ? String(format:"%.2f GiB worker peak",mib/1024) :
                           String(format:"%.1f MiB worker peak",mib)
    }
}
