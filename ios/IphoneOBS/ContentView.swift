import SwiftUI

struct ContentView: View {
    @StateObject private var model = StreamController()
    @Environment(\.scenePhase) private var scenePhase

    var body: some View {
        GeometryReader { geo in
            let landscape = geo.size.width > geo.size.height
            Group {
                if landscape {
                    HStack(spacing: 0) {
                        preview
                        controls
                            .frame(width: min(360, geo.size.width * 0.38))
                    }
                } else {
                    VStack(spacing: 0) {
                        preview
                        controls
                    }
                }
            }
        }
        .preferredColorScheme(.dark)
        .onChange(of: scenePhase) { phase in
            if phase != .active, model.streaming {
                model.status = "iOS suspends the camera in the background. Keep IphoneOBS open."
            }
        }
    }

    private var preview: some View {
        CameraPreviewView(session: model.camera.session)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(Color.black)
    }

    private var controls: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("IphoneOBS")
                .font(.title2.weight(.semibold))
            Text("Back camera locked to 1920×1080 at 30 fps. Video only, no microphone.")
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Text("Device name")
                .font(.caption)
                .foregroundStyle(.secondary)
            TextField("Name shown in OBS", text: $model.deviceName)
                .textFieldStyle(.roundedBorder)
                .disabled(model.streaming)
                .autocorrectionDisabled()
                .textInputAutocapitalization(.words)

            HStack {
                Text("Listen port")
                Spacer()
                Text(model.listenPort == 0 ? "—" : String(model.listenPort))
                    .font(.system(.body, design: .monospaced))
            }
            HStack {
                Text("OBS clients")
                Spacer()
                Text(String(model.clientCount))
                    .font(.system(.body, design: .monospaced))
            }

            Button(model.streaming ? "Stop streaming" : "Start streaming") {
                model.toggleStreaming()
            }
            .buttonStyle(.borderedProminent)
            .disabled(!model.cameraReady && !model.streaming)

            Text(model.status)
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
        }
        .padding(20)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(Color(white: 0.12))
    }
}
