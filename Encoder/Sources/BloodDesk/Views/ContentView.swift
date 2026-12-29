import SwiftUI
import AppKit

struct ContentView: View {
    @ObservedObject var queue: ExportQueue
    @State private var targeted = false
    @State private var showPlugins = false

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                Image(systemName: "rectangle.stack.badge.play.fill")
                    .font(.system(size: 23, weight: .medium))
                    .foregroundStyle(.pink)
                Text("Export queue").font(.title2.bold())
                if !queue.jobs.isEmpty {
                    Text(queue.jobs.count.formatted()).foregroundStyle(.secondary).monospacedDigit()
                }
                Spacer()
                if queue.jobs.contains(where: { $0.status == .done }) {
                    Button("Clear finished") { queue.jobs.removeAll { $0.status == .done } }
                        .buttonStyle(.link).disabled(queue.active)
                }
                Button { queue.showingComparison = true } label: {
                    Label("Compare", systemImage:"rectangle.split.2x1")
                }.controlSize(.large).disabled(queue.active)
                    .help("Compare two finished exports on their original timeline")
                Button { showPlugins=true } label: {
                    Label("Adobe plug-ins", systemImage:"puzzlepiece.extension")
                }.controlSize(.large).keyboardShortcut("i", modifiers:[.command,.shift])
                Button(action: queue.browse) { Label("Add Files…", systemImage: "plus") }
                    .controlSize(.large).disabled(queue.active)
            }
            .padding(.horizontal,24).padding(.vertical,17)
            Divider()
            Group {
                if queue.jobs.isEmpty {
                    VStack(spacing: 11) {
                        Image(systemName: "film.stack")
                            .font(.system(size: 45,weight: .light))
                            .foregroundStyle(targeted ? Color.pink : Color.secondary)
                        Text("Drop movies or an Adobe project").font(.system(size: 19, weight: .semibold))
                        Text("MP4, MOV, M4V, Premiere Pro or After Effects with compatible edits")
                            .foregroundStyle(.secondary)
                        Button("Choose Files…", action: queue.browse)
                            .controlSize(.large).padding(.top,6)
                    }
                    .frame(maxWidth: .infinity,maxHeight: .infinity)
                    .background(.quaternary.opacity(0.35),in: RoundedRectangle(cornerRadius: 14))
                    .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(targeted ? Color.pink : Color.secondary.opacity(0.28),style: StrokeStyle(lineWidth: 1.5, dash: [6,5])))
                    .padding(22)
                } else {
                    List(queue.jobs) { job in
                        JobRow(job: job, queue: queue)
                    }.listStyle(.plain)
                }
            }
            .frame(maxWidth: .infinity,maxHeight: .infinity)
            .contentShape(Rectangle())
            .dropDestination(for: URL.self) { files, _ in queue.add(files); return true } isTargeted: { targeted = $0 }
            Divider()
            VStack(alignment: .leading,spacing: 14) {
                HStack(spacing: 18) {
                    Picker("Export",selection: Binding(get: { queue.mode }, set: { queue.chooseMode($0) })) {
                        ForEach(Mode.allCases) { mode in Text(mode.rawValue).tag(mode) }
                    }
                    .disabled(queue.active).pickerStyle(.segmented).frame(minWidth: 630, maxWidth: 680)
                    if queue.showBitrate {
                        HStack(spacing: 6) {
                            TextField("Mbps",value: $queue.bitrate,format: .number.grouping(.never))
                                .disabled(queue.active).textFieldStyle(.roundedBorder).frame(width:52)
                            Text("Mbps").foregroundStyle(.secondary)
                        }
                    }
                    Spacer()
                }
                if queue.mode == .premiere {
                    HStack(spacing: 18) {
                        Picker("Video", selection: $queue.premiereRender) {
                            ForEach(PremiereRender.allCases) { v in Text(v.name).tag(v) }
                        }.frame(width: 250)
                        Picker("Audio", selection: $queue.premiereSound) {
                            ForEach(PremiereSound.allCases) { a in Text(a.name).tag(a) }
                        }.frame(width: 242)
                        Toggle("Embed XMP", isOn: $queue.premiereXMP)
                            .help("Include Adobe metadata in the movie. It can contain paths and edit information.")
                    }.disabled(queue.active)
                } else if queue.mode == .recut {
                    HStack {
                        Button("Choose previous export…", action: queue.choosePrevious).disabled(queue.active)
                        Text(queue.previous?.lastPathComponent ?? "Select a movie with a saved edit map")
                            .foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
                        Spacer(minLength: 8)
                        Toggle("Optimize for local playback", isOn: $queue.localRecut)
                            .disabled(queue.active).fixedSize()
                            .help("On APFS, try reordering every shot without rewriting the media. Leave off for web delivery or streaming.")
                    }
                } else if queue.mode == .copy {
                    Toggle("Optimize for local playback", isOn: $queue.localCopy)
                        .disabled(queue.active)
                        .help("Try a local APFS copy for a complete reorder of one H.264 source. Other compatible cuts use a sequential MP4.")
                } else if queue.mode == .h264 && queue.profile.matching {
                    Toggle("Match AAC audio using Adobe Media Encoder", isOn: Binding(
                        get: { queue.profile.adobeSound },
                        set: { queue.profile = queue.profile.sound($0) }
                    ))
                    .disabled(queue.active)
                    .help("Optional. Uses the installed Media Encoder 2027 for the audio tracks only. Requires 48 kHz stereo and space for temporary PCM audio.")
                } else if queue.mode == .h264 && queue.profile.supportsMap {
                    Toggle("Save edit map for future recuts", isOn: $queue.saveMap)
                        .disabled(queue.active)
                        .help("Uses an APFS extended attribute. One source, no effects. Only the included frames can be reused.")
                }
                if queue.moviesOnly && !queue.active {
                    HStack(spacing: 8) {
                        Text("Frame ranges").foregroundStyle(.secondary)
                        TextField("Whole movie", text: $queue.ranges)
                            .textFieldStyle(.roundedBorder).frame(maxWidth: 220).monospacedDigit()
                        Text("Try 60:120,0:60. Starts at 0 and excludes the end.")
                            .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false,vertical:true)
                    }
                    .help("Use the same ranges for each queued movie. Append :mono, :mirror, :matte, :vflip or :rotate180 to a rendered span.")
                }
                if queue.mode == .revision {
                    RevisionView(revision: $queue.revision).disabled(queue.active)
                }
                HStack(spacing: 14) {
                    Text((queue.mode == .recut && queue.localRecut) || (queue.mode == .copy && queue.localCopy)
                        ? "Best for local review on this Mac. A complete reorder can reuse the media on APFS. Leave this off for streaming."
                        : queue.guidance)
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal:false, vertical:true)
                    Spacer(minLength: 0)
                    if queue.mode == .h264 {
                        Picker("Profile", selection: Binding(
                            get: { queue.profile.picturePreset },
                            set: { queue.profile = $0.sound(queue.profile.adobeSound) }
                        )) {
                            ForEach(H264Profile.allCases.filter { !$0.adobeSound }) { p in Text(p.rawValue).tag(p) }
                        }
                        .labelsHidden().disabled(queue.active).frame(width: 220)
                        .onChange(of: queue.profile.picturePreset) { _, value in
                            if let rate = value.bitrate { queue.bitrate = rate }
                            if !value.supportsMap { queue.saveMap = false }
                        }
                    } else if queue.mode == .hevc {
                        Toggle("Constant bitrate",isOn: $queue.cbr).disabled(queue.active).fixedSize()
                            .help("Keep the video rate near the target. Hardware support required.")
                    }
                }
                HStack(spacing:10) {
                    Menu {
                        Button("Ask when exporting") { queue.folder = nil }
                        Button("Choose Folder…", action: queue.chooseFolder)
                    } label: {
                        Label(queue.folder?.lastPathComponent ?? "Choose export folder…", systemImage:"folder")
                            .lineLimit(1)
                    }.disabled(queue.active).frame(maxWidth: 350, alignment: .leading).help(queue.folder?.path ?? "Choose where to save the exported movies")
                    Spacer()
                    if queue.active {
                        Button("Stop Queue",role:.destructive,action:queue.stop)
                            .controlSize(.large).keyboardShortcut(.cancelAction)
                    } else {
                        Button(action:queue.start) {
                            Label(queue.pending>1 ? "Export \(queue.pending) Files" : "Export",systemImage:"play.fill")
                                .frame(minWidth: 88)
                        }.controlSize(.large).buttonStyle(.borderedProminent)
                            .keyboardShortcut(.defaultAction).disabled(queue.pending==0)
                    }
                }
            }
            .padding(.horizontal,24).padding(.vertical,18)
        }
        .tint(.pink)
        .frame(minWidth: 875,minHeight: queue.mode == .revision ? 610 : 512)
        .sheet(isPresented:$showPlugins) { AdobePlugins() }
        .sheet(isPresented:$queue.showingComparison) {
            ComparisonView(candidate: queue.jobs.last(where: { $0.status == .done })?.result)
        }
        .alert("Check your export", isPresented: Binding(get: { !queue.alert.isEmpty },set: { if !$0 { queue.alert="" } })) {
            Button("OK") { queue.alert = "" }
        } message: { Text(queue.alert) }
    }
}
