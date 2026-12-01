import Foundation

enum CameraPipelineError: Error, CustomStringConvertible {
    case noCamera
    case no1080p30Format
    case cannotAddInput
    case cannotAddOutput
    case encoder(OSStatus)
    case listener(String)

    var description: String {
        switch self {
        case .noCamera:
            return "No back camera."
        case .no1080p30Format:
            return "This iPhone has no 1920×1080 format that supports 30 fps."
        case .cannotAddInput:
            return "Could not add the camera input."
        case .cannotAddOutput:
            return "Could not add the video output."
        case .encoder(let status):
            return "H.264 encoder rejected the Baseline real-time setup (OSStatus \(status))."
        case .listener(let message):
            return message
        }
    }
}
