import SwiftUI
import ReplayKit

@main
struct ReplayKitStreamerApp: App {
    var body: some Scene {
        WindowGroup {
            ContentView()
        }
    }
}

struct BroadcastPickerView: UIViewRepresentable {
    let preferredExtension: String

    func makeUIView(context: Context) -> RPSystemBroadcastPickerView {
        let picker = RPSystemBroadcastPickerView(frame: CGRect(x: 0, y: 0, width: 64, height: 64))
        picker.preferredExtension = preferredExtension
        picker.showsMicrophoneButton = false
        return picker
    }

    func updateUIView(_ uiView: RPSystemBroadcastPickerView, context: Context) {
        uiView.preferredExtension = preferredExtension
    }
}

struct ContentView: View {
    private var extensionBundleId: String {
        (Bundle.main.bundleIdentifier ?? "com.pcm.ios.streamer") + ".Broadcast"
    }

    var body: some View {
        VStack(spacing: 20) {
            Text("PCM iOS ReplayKit USB")
                .font(.title2.bold())
            Text("1. Plug iPhone XS into Windows PC via USB.\n2. Tap the record circle below to start streaming over port 8200.\n3. Switch to Free Fire.")
                .multilineTextAlignment(.center)
                .font(.callout)
                .foregroundColor(.secondary)
                .padding(.horizontal)

            BroadcastPickerView(preferredExtension: extensionBundleId)
                .frame(width: 72, height: 72)

            Text("Extension ID: \(extensionBundleId)")
                .font(.caption2)
                .foregroundColor(.secondary)
        }
        .padding()
    }
}
