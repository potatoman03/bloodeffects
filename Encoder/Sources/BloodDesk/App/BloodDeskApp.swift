import SwiftUI

@main
struct BloodDeskApp: App {
    @StateObject private var queue = ExportQueue()
    var body: some Scene {
        Window("Blood Encoder", id: "queue") {
            ContentView(queue: queue)
                .onOpenURL { queue.open($0) }
                .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in
                    queue.stop()
                }
                .onAppear {
                    NSApp.setActivationPolicy(.regular)
                    NSApp.activate(ignoringOtherApps: true)
                }
        }
        .defaultSize(width: 888, height: 566)
        .commands {
            CommandGroup(replacing: .newItem) {
                Button("Add Files…", action: queue.browse).keyboardShortcut("o")
            }
            CommandMenu("Export") {
                Button("Compare Exports…") { queue.showingComparison = true }
                    .keyboardShortcut("k", modifiers: [.command, .shift])
                    .disabled(queue.active || queue.showingComparison)
                Divider()
                Button("Render Premiere Sequence") { queue.selectPremiere(.automatic) }
                    .keyboardShortcut("r", modifiers: [.command, .option])
                    .disabled(queue.active)
                Button("Fast Premiere Cuts") { queue.selectPremiere(.fast) }
                    .disabled(queue.active)
                Divider()
                Button("Match After Effects at 15 Mbps") { queue.selectMatch(premiere: false) }
                    .disabled(queue.active)
                Button("Match Premiere at 76 Mbps") { queue.selectMatch(premiere: true) }
                    .disabled(queue.active)
                Divider()
                Button("Parallel H.264 at 15 Mbps") { queue.selectFresh(highRate: false) }
                    .keyboardShortcut("1", modifiers: [.command, .option])
                    .disabled(queue.active)
                Button("Parallel H.264 at 76 Mbps") { queue.selectFresh(highRate: true) }
                    .keyboardShortcut("2", modifiers: [.command, .option])
                    .disabled(queue.active)
            }
        }
    }
}
