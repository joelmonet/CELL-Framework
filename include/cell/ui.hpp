#pragma once

#include <cell/plugin.hpp>
#include <cell/commands.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cell::ui {
#if defined(_WIN32)
// The format's last module exit calls this on its GUI/lifecycle thread, after
// views close and before the OS loader lock. Lazy services can reopen on entry.
void shutdownNativePlatformServices();
#endif

struct Point { double x{}, y{}; };
struct Rect {
    double x{}, y{}, width{}, height{};
    bool contains(Point p) const noexcept { return p.x >= x && p.y >= y && p.x < x + width && p.y < y + height; }
    Rect inset(double amount) const noexcept { return {x+amount, y+amount, std::max(0.0,width-2*amount), std::max(0.0,height-2*amount)}; }
};
struct Color {
    std::uint32_t argb = 0xff000000;
    constexpr explicit Color(std::uint32_t value) : argb(value) {}
};
struct GradientStop { double offset{}; Color color{0xff000000}; };
enum class GradientKind { solid, linear, radial, conic };
enum class PaintBlend { normal, multiply, screen };
struct FillGeometry {
    GradientKind kind = GradientKind::solid;
    Point from, to;
    double angleRadians{};
};
class Surface;
struct VectorCommand {
    enum class Kind {move,line,quadratic,cubic,close};
    Kind kind{};
    Point first,second,third;
};
struct TextMetrics {double advance{},ascent{},descent{},left{},top{},right{},bottom{};};
enum class Typeface {interfaceText,brandGrotesk,brandCondensed,monospace};
struct DecodedImage {int width{},height{};std::vector<std::uint32_t> pixels;};
// Worker-safe image decoding, bounded before allocating a full decoded frame.
DecodedImage decodeImage(std::span<const std::byte>,std::size_t maximumPixels=16u*1024*1024,unsigned maximumEdge=0);

class Canvas {
public:
    // Internal: `nativeContext` is a cell::ui::detail::DrawTarget (Blend2D or GPU).
    explicit Canvas(void* nativeContext, void* fontFace,void* boldFace=nullptr,void* monoFace=nullptr,void* brandGrotesk=nullptr,void* brandCondensed=nullptr);
    void save();
    void restore();
    void scale(double x, double y);
    void translate(double x, double y);
    void skew(double x,double y);
    void rotate(double radians);
    void transform(double a,double b,double c,double d,double e,double f);
    void opacity(double amount);
    void blend(PaintBlend operation);
    void clip(Rect);
    void fill(Rect, Color);
    void rounded(Rect, double radius, Color);
    void strokeRounded(Rect,double radius,Color,double width=1);
    void gradient(Rect, Color top, Color bottom, double radius = 0);
    void gradient(Rect,std::span<const GradientStop>,Point from,Point to,double radius=0,bool ellipse=false);
    void gradientPolygon(std::span<const Point>,Color first,Color last,Point from,Point to);
    void fillGeometry(Rect, std::span<const GradientStop>, FillGeometry,
                      std::array<double, 4> corners = {}, bool ellipse = false, double strokeWidth = 0);
    void strokeCorners(Rect, std::array<double, 4> corners, Color, double width);
    void circle(Point, double radius, Color);
    void strokeCircle(Point,double radius,Color,double width=1);
    void ellipse(Rect,Color,double strokeWidth=0);
    void path(std::span<const VectorCommand>,Color,double strokeWidth=0,bool rounded=false);
    void pathGradient(std::span<const VectorCommand>,std::span<const GradientStop>,Point from,Point to,bool radial=false);
    void line(Point from, Point to, Color, double thickness = 1);
    void polyline(std::span<const Point>, Color, double thickness = 1, bool closed = false, bool filled = false);
    void text(Point baseline, std::string_view, double size, Color);
    void textWeighted(Point baseline,std::string_view,double size,Color,float weight,Typeface=Typeface::interfaceText);
    void fittedText(Rect,std::string_view,Color,float weight=400,double shear=0,Typeface=Typeface::interfaceText);
    double textWidth(std::string_view,double size,float weight=400,Typeface=Typeface::interfaceText)const;
    TextMetrics textMetrics(std::string_view,double size,float weight=400,Typeface=Typeface::interfaceText)const;
    // Font coverage alone does not qualify bidi, shaping or input support.
    std::size_t missingGlyphs(std::string_view,Typeface=Typeface::interfaceText)const;
    void textMono(Point baseline,std::string_view,double size,Color);
    double monoWidth(std::string_view,double size)const;
    bool svgPath(std::string_view,Rect,Color,double stroke=1.8);
    bool svgPath(std::string_view, Rect bounds, Color, double stroke, Rect viewBox, Point opticalOffset);
    void image(const Surface&,Rect destination);
    void image(const Surface&,Rect destination,Rect source,bool nearest);
    void tileImage(const Surface&, Rect destination, Rect source, Point repeatSize, Point origin);
private:
    void* context_{};
    void* fontFace_{};
    void* boldFace_{};
    void* monoFace_{};
    void* brandGrotesk_{};void* brandCondensed_{};
    void*face(Typeface,float weight=400)const noexcept;
};

class Surface {
public:
    class PaintSession {
      public:
        ~PaintSession();
        Canvas& canvas() noexcept;
      private:
        friend class Surface;
        struct Impl;
        explicit PaintSession(Surface&);
        std::unique_ptr<Impl> impl_;
    };
    Surface();
    ~Surface();
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    void resize(int width, int height);
    void render(const std::function<void(Canvas&)>&);
    std::unique_ptr<PaintSession> beginPaint();
    // GUI thread, not while painting: the pixel memory for direct writes
    // (premultiplied ARGB32, `stride()` bytes per row).
    std::uint32_t* writablePixels();
    // GUI thread only. Packed premultiplied ARGB32, tightly packed input rows.
    void setPixels(std::span<const std::uint32_t>,int width,int height);
    bool writePng(const std::string& path) const;
    const void* pixels() const;
    std::intptr_t stride() const;
    int width() const;
    int height() const;
private:
    friend class Canvas;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class PointerAction { down, move, up, wheel, context, cancel };
enum class PointerKind { mouse, touch, pen };
enum class PointerButton {primary,secondary,middle};
struct PointerIdentity {
    std::uint64_t value{};
    PointerKind kind=PointerKind::mouse;
    bool operator==(const PointerIdentity&) const = default;
};
struct PointerEvent {
    PointerAction action{};
    Point position;
    double wheel{};
    bool fine{};
    bool reset{};
    PointerIdentity identity;
    bool control{},alt{},command{};
    PointerButton button=PointerButton::primary;
};
namespace keys {
inline constexpr int up=1000,down=1001,left=1002,right=1003,reverseTab=1004,
    contextMenu=1005,home=1006,end=1007,deleteKey=127;
}
struct KeyEvent {
    int key{};
    bool shift{},control{},alt{},command{},repeat{};
    char32_t text{};
};
enum class AccessibleAction { focus,activate,increment,decrement,setValue };
struct ControlInfo {
    enum class Role {slider,textbox,button,choice,group};
    ParamId id{};Rect bounds;Role role{};std::string label;bool enabled=true;
    // Editor identities are independent of host parameter IDs. A custom view
    // supplies stable identities for buttons and multiple faces of a parameter.
    std::uint64_t identity{};
    std::string accessibleName,valueText,unit;
    double value{},minimum{},maximum{};
    bool hasValue{};
};

// The user's operating-system accessibility and display settings. Native
// windows read them when they open and again when they change, and pass
// them to Editor::systemAccessibilityChanged. CELL_SYSTEM_ACCESSIBILITY
// ("high-contrast,reduce-motion,reduce-transparency,dark,text-scale=1.5")
// overrides the system, for testing and for desktops that do not report them.
struct SystemAccessibility {
    bool highContrast{};        // the user asked for stronger contrast
    bool reduceMotion{};        // avoid animation that is not essential
    bool reduceTransparency{};  // prefer opaque surfaces over glow and blur
    bool darkMode{};
    double textScale = 1;       // 1 = normal; Windows text size, GNOME text scaling
    bool operator==(const SystemAccessibility&) const = default;
};
// GUI thread. Reads the current settings; on Linux this is a D-Bus call to
// the desktop portal, so prefer the value a Window passes to the editor.
SystemAccessibility systemAccessibility();

// A layer is a rectangle of the editor that redraws on its own, on top of
// what Editor::paint drew there, without paint running again. Use layers for
// content that changes every frame over a still background: level meters,
// waveforms, scopes, playheads, gain-reduction needles. Ids are chosen by
// the editor and must be unique; bounds are logical editor coordinates.
struct LayerInfo {
    std::uint32_t id{};
    Rect bounds;
};

// Input, control inspection and accessibility actions run on the GUI thread.
// Native bridges must copy snapshots and marshal calls from other threads.
class Editor {
public:
    // True when product callbacks address a separate audio component rather
    // than the Engine passed to createEditor (for example VST3 controllers).
    bool remoteProductState{};
    virtual ~Editor() = default;
    virtual void paint(Canvas&, Rect bounds) = 0;
    virtual bool pointer(const PointerEvent&) = 0;
    virtual bool key(int) { return false; }
    virtual bool keyboard(const KeyEvent& event) { return key(event.key); }
    // Kept separate so existing editor shortcuts do not fire again on key-up.
    virtual bool keyReleased(const KeyEvent&) { return false; }
    virtual void cancelInput() { pointer({PointerAction::cancel}); }
    virtual bool accessibleAction(std::uint64_t,AccessibleAction,double=0) { return false; }
    // GUI thread: the window read new system settings (and once when it
    // opens). The default stores them in `accessibilitySettings` and repaints.
    virtual void systemAccessibilityChanged(const SystemAccessibility& settings) { accessibilitySettings = settings; if (invalidate) invalidate(); }
    SystemAccessibility accessibilitySettings;
    // GUI thread. Asks the screen reader to speak `text` without moving
    // focus: a preset loaded, a clip warning, a finished analysis. Polite
    // messages wait for current speech; assertive ones interrupt it. The
    // window delivers queued messages on its next frame (UI Automation
    // notification, NSAccessibility announcement, AT-SPI Announcement).
    // Without a window or screen reader they are dropped. Repeating the same
    // text within half a second is ignored; at most 8 wait at once.
    enum class Politeness : std::uint8_t { polite, assertive };
    struct Announcement { std::string text; Politeness politeness = Politeness::polite; };
    void announce(std::string_view text, Politeness politeness = Politeness::polite);
    // For windows: takes the queued messages.
    std::vector<Announcement> takeAnnouncements() { return std::exchange(announcements_, {}); }
private:
    std::vector<Announcement> announcements_;
    std::string lastAnnouncement_;
    std::uint64_t lastAnnouncementTime_{};
public:
    // Layers, drawn in this order after paint. paint() draws what lies under
    // a layer (its background) and not the layer's own content. Changing the
    // list or a layer's bounds repaints the whole editor once, on the next
    // frame that paints: call invalidate() after changing them.
    virtual std::span<const LayerInfo> layers() const noexcept { return {}; }
    // Draws one layer over its background. `bounds` are the layer's logical
    // bounds; the canvas is clipped to them.
    virtual void paintLayer(std::uint32_t id, Canvas&, Rect bounds) { (void)id; (void)bounds; }
    // GUI thread: redraw a layer on the next frame. Cheap; call it from tick()
    // when new meter or waveform data arrives, and return false from tick().
    void refreshLayer(std::uint32_t id) {
        if (std::find(layerRefreshes_.begin(), layerRefreshes_.end(), id) == layerRefreshes_.end()) layerRefreshes_.push_back(id);
    }
    bool layersPending() const noexcept { return !layerRefreshes_.empty(); }
    // For windows: takes the requested layer ids.
    std::vector<std::uint32_t> takeLayerRefreshes() { return std::exchange(layerRefreshes_, {}); }
private:
    std::vector<std::uint32_t> layerRefreshes_;
public:
    virtual std::uint64_t focusedControl()const noexcept{return 0;}
    virtual bool tick() { return false; }
    virtual int pointerCursor()const noexcept{return 0;}
    // Native GUI thread: a format may fetch display data before the editor ticks.
    bool advanceFrame() { if (synchronize) synchronize(); return tick(); }
    virtual void visibility(bool value) { if (visibilityChanged) visibilityChanged(value); }
    virtual const char* title() const noexcept { return "Cell / Interface Gallery"; }
    virtual Point preferredSize()const noexcept{return {1000,620};}
    virtual bool preserveAspectRatio()const noexcept{return true;}
    virtual std::span<const ControlInfo> controls()const noexcept{return {};}
    virtual Point constrainSize(Point p)const noexcept{p.x=std::clamp(p.x,500.,4000.);p.y=p.x*620/1000;return p;}
    std::uintptr_t nativeWindowHandle{};double nativeWindowScale=1;
    std::function<bool(std::span<const std::string>,bool)>externalFilesDrag;
    std::function<bool(std::span<const std::string>,Point)>onFilesDropped;
    std::function<void()> invalidate;
    // Native windows install this to repaint and present only part of the
    // editor. Area is in logical editor coordinates, like paint and pointer.
    std::function<void(Rect)> invalidateArea;
    // Marks one area for repainting. Equivalent to a full invalidate when the
    // window cannot track partial updates. A tick() that returns true still
    // repaints everything, so editors that animate only a meter or display
    // can call this from tick() and return false.
    void invalidateRegion(Rect area){if(invalidateArea)invalidateArea(area);else if(invalidate)invalidate();}
    std::function<void()> synchronize;
    std::function<void()> editsAvailable;
    std::function<void(bool)> visibilityChanged;
    std::function<bool(int,int)> requestSize;
    std::function<bool(std::span<const std::byte>)> restoreProductState;
    // Split-component formats acknowledge the processor's actual restore.
    // Acceptance alone must not advance an undo cursor or swap A/B snapshots.
    std::function<std::uint64_t(std::span<const std::byte>)> requestProductRestore;
    std::function<RestoreStatus(std::uint64_t)> productRestoreStatus;
    std::function<std::uint64_t(std::span<const std::byte>)> requestProductCommand;
    std::function<RestoreStatus(std::uint64_t)> productCommandStatus;
    std::function<bool(std::span<const std::byte>)> productCommand;
    // Ephemeral gestures such as controller MIDI. Adapters route these to
    // the component without marking a preset/project as edited.
    std::function<bool(std::span<const std::byte>)> transientInput;
    // GUI thread: request a read-only snapshot; an asynchronous format may
    // return no data until a later poll of the same request. The second
    // argument discards prior replies when an action requires a fresh result.
    std::function<std::vector<std::byte>(std::span<const std::byte>,bool)> productQuery;
    // GUI thread. Probe at use time: host support can change on attachment.
    // Positions use the same surface coordinates as PointerEvent; adapters
    // translate them to the native view before opening the host's own menu.
    std::function<bool(ParamId)> hostParameterMenuAvailable;
    std::function<bool(ParamId,Point)> showHostParameterMenu;
};

// How a native window puts its Surface on screen. Drawing is always done by
// Canvas; presentation decides how changed pixels reach the display.
// `automatic` uses the platform GPU presenter (Metal on macOS, Direct3D 11 on
// Windows, OpenGL through GLX on X11) and falls back to the software path
// (CoreGraphics, GDI, X11 images) if the GPU path cannot start or later
// fails. `gpu` behaves the same but records why a fallback happened as a
// requested-GPU failure. The CELL_UI_PRESENTER environment variable
// ("software" or "gpu") overrides the requested value.
enum class WindowPresentation { automatic, software, gpu };
// Paints the whole editor, then each of its layers clipped to its bounds:
// what a window shows. For screenshots, offscreen renders and tests.
void paintWithLayers(Canvas&, Editor&, Rect bounds);

struct WindowPresentationStats {
    std::string backend = "none";
    bool gpu{};
    std::string fallbackReason;
    std::uint64_t frames{}, partialFrames{};
    // Frames that redrew only layers, without calling Editor::paint.
    std::uint64_t layerOnlyFrames{};
    std::uint64_t layerPaints{};
    // Frame pacing: the display's refresh rate (0 when unknown) and the rate
    // the window aims for after Window::setFrameRateLimit.
    double displayRefreshRate{}, targetFrameRate{};
    std::uint64_t lastPresentedPixels{};
    double lastPaintMilliseconds{}, lastPresentMilliseconds{};
    double worstPaintMilliseconds{}, worstPresentMilliseconds{};
};

// Native window and embedded editor share the same Surface and input path.
// All methods must run on the host's GUI thread. No private GUI/audio threads.
class Window {
public:
    explicit Window(Editor&);
    ~Window();
    // Takes effect at the next open(). Defaults to WindowPresentation::automatic.
    void setPresentation(WindowPresentation);
    WindowPresentationStats presentationStats() const;
    // Frames follow the refresh rate of the display the window is on, up to
    // this limit (default 60; 0 means the display rate, at most 240).
    // Editors that animate smoothly on 120 Hz displays raise it; editors
    // that want to save power lower it. Effective immediately.
    void setFrameRateLimit(double framesPerSecond);
    // Milliseconds between frames at the current target rate. Plug-in
    // adapters register host timers with this period; poll() also skips
    // painting when called sooner than this.
    int frameInterval() const;
    bool open(std::uintptr_t parent = 0, int width = 1000, int height = 620);
    void close();
    void setPosition(int x,int y);
    void setSizeLimits(int minWidth,int minHeight,int maxWidth,int maxHeight);
    void show(bool visible);
    bool resize(int width, int height);
    bool beginFileDrag(std::span<const std::string>,bool move=false);
    // Open/resize use native parent-window coordinates. Editor painting,
    // hit testing and control bounds use logical coordinates. Cocoa raster
    // backing density is separate from this host-provided content scale.
    bool setContentScaleFactor(double);
    double contentScaleFactor()const noexcept;
    void poll();
    bool isOpen() const;
    std::uintptr_t nativeHandle() const;
    Point toNativePoint(Point surfacePoint)const;
private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace cell::ui

namespace cell::plugin {
// Each lab profile supplies its own editor behind the same format adapter.
std::unique_ptr<ui::Editor> createEditor(Engine&);
}
