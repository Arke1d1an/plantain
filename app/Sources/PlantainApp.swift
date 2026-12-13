import SwiftUI

@main
struct PlantainApp: App {
    @StateObject private var model = MixerModel()

    var body: some Scene {
        WindowGroup("Plantain") {
            ContentView()
                .environmentObject(model)
                .environmentObject(model.meters)
                .frame(minWidth: 1240, minHeight: 600)
                .preferredColorScheme(.dark)
        }
        .windowResizability(.contentMinSize)
        .commands {
            CommandMenu("Mixer") {
                Button("Restart Engine") { model.restart() }.keyboardShortcut("r")
                Button("Stop Engine") { model.stop() }.keyboardShortcut(".")
                Divider()
                Button("Reset All Settings") { model.resetToDefaults() }
            }
        }
    }
}
