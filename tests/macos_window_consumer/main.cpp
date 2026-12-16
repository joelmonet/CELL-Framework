// SPDX-License-Identifier: Apache-2.0
#include <cell/file_dialog.hpp>
#include <cell/ui.hpp>
#include <chrono>
#include <string>
#include <thread>

namespace {
using namespace cell::ui;

class Probe : public Editor {
public:
    Window* window{};

    const char* title() const noexcept override { return "Cell Window Probe"; }

    void paint(Canvas& canvas, Rect bounds) override {
        canvas.fill(bounds, Color{0xff152126});
        canvas.text({20, 42}, "Cell macOS window", 24, Color{0xfff0f0ef});
        canvas.rounded(openButton, 6, Color{0xff2a6572});
        canvas.text({32, 97}, "Open audio file", 16, Color{0xfff0f0ef});
        canvas.text({20, 142}, "Press R to change orientation", 15, Color{0xffa8c6cc});
        canvas.text({20, 174}, status, 14, Color{0xfff0f0ef});
    }

    bool pointer(const PointerEvent& event) override {
        if (event.action != PointerAction::down || !openButton.contains(event.position))
            return false;
        status = dialog.open({nativeWindowHandle, "Choose an audio file", {}, {".wav", ".aiff"}})
            ? "File panel open" : "Could not open file panel";
        if (invalidate) invalidate();
        return true;
    }

    bool key(int keyCode) override {
        if (keyCode != 'r' && keyCode != 'R') return false;
        portrait = !portrait;
        window->resize(portrait ? 320 : 540, portrait ? 540 : 280);
        return true;
    }

    bool tick() override {
        auto result = dialog.poll();
        if (!result) return false;
        status = result->cancelled ? "File selection cancelled" :
            result->error.empty() ? result->path.filename().string() : result->error;
        return true;
    }

private:
    static constexpr Rect openButton{20, 72, 170, 42};
    FileDialog dialog;
    std::string status = "Choose a WAV or AIFF file";
    bool portrait{};
};
}

int main() {
    Probe editor;
    Window window(editor);
    editor.window = &window;
    window.setPresentation(WindowPresentation::software);
    if (!window.open(0, 540, 280)) return 1;
    window.show(true);
    while (window.isOpen()) {
        window.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(window.frameInterval()));
    }
}
