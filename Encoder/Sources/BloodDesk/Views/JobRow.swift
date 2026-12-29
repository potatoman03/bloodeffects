import SwiftUI
struct JobRow: View {
    let job: ExportJob
    @ObservedObject var queue: ExportQueue
    var body: some View {
        HStack(spacing:14) {
            Image(systemName: ["aep","prproj"].contains(job.source.pathExtension.lowercased()) ? "timeline.selection" : "film")
                .font(.title2).frame(width:36,height:40).foregroundStyle(.secondary)
            VStack(alignment:.leading,spacing:4) {
                HStack(spacing: 8) {
                    Text(job.source.lastPathComponent).lineLimit(1).truncationMode(.middle).font(.headline)
                    if let selection = job.selection {
                        Text(selection.summary).font(.callout).monospacedDigit().fixedSize()
                    }
                }
                Text(job.message.isEmpty ? job.source.deletingLastPathComponent().path : job.message)
                    .foregroundStyle(job.status == .failed ? Color.orange : Color.secondary)
                    .font(.callout).lineLimit(job.status == .failed ? 4 : 1).truncationMode(.middle)
                    .help(job.message.isEmpty ? job.source.path : job.message).textSelection(.enabled)
                if let rendered = job.premiereReport {
                    HStack(spacing:9) {
                        Text(rendered).lineLimit(1).truncationMode(.middle).help(rendered)
                        if let bytes=job.peakBytes, bytes>0 {
                            Text(WorkerFootprint.caption(bytes).replacingOccurrences(of: "worker", with: "Adobe"))
                                .fixedSize()
                                .help("Sampled peak physical memory of the private Media Encoder process and its children. Excludes open editors, this app and system services.")
                        }
                    }.font(.callout).monospacedDigit().foregroundStyle(.secondary)
                }
                if let report=job.report {
                    HStack(spacing:9) {
                        Text(report.summary).lineLimit(1).help(report.detail).accessibilityLabel(report.detail)
                        if let bytes=job.peakBytes {
                            Text(WorkerFootprint.caption(bytes))
                                .help("Sampled physical memory of the export worker and its child process. Excludes the editor, this app and system services.")
                                .fixedSize()
                        }
                    }.font(.callout).monospacedDigit().foregroundStyle(.secondary)
                }
                if job.status == .working { ProgressView(value: job.progress).controlSize(.small) }
            }
            Spacer()
            if job.status == .working {
                Text(job.progress,format:.percent.precision(.fractionLength(0))).monospacedDigit()
            } else if let url = job.result {
                Image(systemName:"checkmark.circle.fill").foregroundStyle(.green)
                Button("Reveal") { NSWorkspace.shared.activateFileViewerSelecting([url]) }
            } else if job.status == .failed {
                Button("Retry") {
                    if let i=queue.jobs.firstIndex(where: { $0.id == job.id }) {
                        queue.jobs[i]=ExportJob(source: job.source, selection: job.selection)
                    }
                }.disabled(queue.active)
            } else {
                Text(job.status.rawValue).foregroundStyle(.secondary)
            }
            Button { queue.jobs.removeAll { $0.id == job.id } } label: {
                Image(systemName:"xmark.circle.fill").font(.title3).foregroundStyle(.tertiary)
            }.buttonStyle(.plain).disabled(queue.active).help("Remove from queue")
        }.padding(.vertical,10).padding(.horizontal,8)
    }
}
