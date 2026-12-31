// SPDX-License-Identifier: Apache-2.0
import AppKit
import ApplicationServices
import Vision

let expectedPath = CommandLine.arguments[1]
let prompt = "You have not yet selected an audio device"
let image = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".jpg")
let canReadAccessibility = AXIsProcessTrusted()
let canPostInput = CGPreflightPostEventAccess()
print("REAPER audio setup observation:", canReadAccessibility, canPostInput)
fflush(stdout)

func screenText() -> [(String, CGRect)] {
    let capture = Process()
    capture.executableURL = URL(fileURLWithPath: "/usr/sbin/screencapture")
    capture.arguments = ["-x", "-t", "jpg", image.path]
    capture.standardError = FileHandle.nullDevice
    defer { try? FileManager.default.removeItem(at: image) }
    do {
        try capture.run()
        capture.waitUntilExit()
        guard capture.terminationStatus == 0 else { return [] }
        let request = VNRecognizeTextRequest()
        request.recognitionLevel = .accurate
        try VNImageRequestHandler(url: image, options: [:]).perform([request])
        return (request.results ?? []).compactMap { observation in
            observation.topCandidates(1).first.map {
                ($0.string.trimmingCharacters(in: .whitespacesAndNewlines), observation.boundingBox)
            }
        }
    } catch {
        return []
    }
}
func declineAdministratorChange(_ observations: [(String, CGRect)]) -> Bool {
    let text = observations.map { $0.0 }.joined(separator: " ").lowercased()
    guard text.contains("reaper wants to make changes"), text.contains("enter your password") else {
        return false
    }
    guard let cancel = observations.first(where: { $0.0.lowercased().hasPrefix("cance") }) else {
        print("Recognized the REAPER authorization dialog with no readable Cancel button.")
        fflush(stdout)
        return false
    }
    let frame = CGDisplayBounds(CGMainDisplayID())
    let point = CGPoint(x: frame.minX + cancel.1.midX * frame.width,
                        y: frame.minY + (1 - cancel.1.midY) * frame.height)
    CGEvent(mouseEventSource: nil, mouseType: .leftMouseDown, mouseCursorPosition: point,
            mouseButton: .left)?.post(tap: .cghidEventTap)
    CGEvent(mouseEventSource: nil, mouseType: .leftMouseUp, mouseCursorPosition: point,
            mouseButton: .left)?.post(tap: .cghidEventTap)
    print("Selected Cancel on REAPER’s unrelated administrator authorization prompt.")
    fflush(stdout)
    return true
}

func value(_ element: AXUIElement, _ attribute: CFString) -> CFTypeRef? {
    var result: CFTypeRef?
    return AXUIElementCopyAttributeValue(element, attribute, &result) == .success ? result : nil
}
func elements(_ parent: AXUIElement, _ attribute: CFString, _ depth: Int) -> [AXUIElement] {
    guard depth > 0 else { return [] }
    let children = value(parent, attribute) as? [AXUIElement] ?? []
    return children + children.flatMap { elements($0, kAXChildrenAttribute as CFString, depth - 1) }
}
var handled = Set<pid_t>()
while true {
    let apps = NSWorkspace.shared.runningApplications.filter { $0.executableURL?.path == expectedPath }
    let observations = canPostInput ? screenText() : []
    if canPostInput && declineAdministratorChange(observations) {
        Thread.sleep(forTimeInterval: 1)
        continue
    }
    for app in apps {
        let pid = app.processIdentifier
        if handled.contains(pid) { continue }
        var pressed = false
        if canReadAccessibility {
            let ui = AXUIElementCreateApplication(pid)
            let windows = value(ui, kAXWindowsAttribute as CFString) as? [AXUIElement] ?? []
            for window in windows {
                let members = elements(window, kAXChildrenAttribute as CFString, 6)
                let audioPrompt = members.contains { item in
                    [kAXValueAttribute, kAXTitleAttribute, kAXDescriptionAttribute].contains { attribute in
                        (value(item, attribute as CFString) as? String)?.contains(prompt) == true
                    }
                }
                if audioPrompt, let no = members.first(where: {
                    value($0, kAXRoleAttribute as CFString) as? String == kAXButtonRole as String &&
                    value($0, kAXTitleAttribute as CFString) as? String == "No"
                }), AXUIElementPerformAction(no, kAXPressAction as CFString) == .success {
                    pressed = true
                }
            }
        }
        if !pressed && canPostInput && app.isActive &&
            observations.map({ $0.0 }).joined(separator: " ").contains(prompt) {
            for down in [true, false] {
                CGEvent(keyboardEventSource: nil, virtualKey: 36, keyDown: down)?.postToPid(pid)
            }
            pressed = true
        }
        if pressed {
            print("Answered REAPER’s first-run audio-device dialog for the offline test.")
            fflush(stdout)
            handled.insert(pid)
        }
    }
    Thread.sleep(forTimeInterval: 1)
}
