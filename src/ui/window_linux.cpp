#include <cell/ui.hpp>
#include <cell/ui_scaling.hpp>
#include "platform_transfer.hpp"
#include "presentation.hpp"
#include "presenter_glx.hpp"
#include "atspi_bridge.hpp"
#include "accessibility.hpp"
#include "gl_context_linux.hpp"
#include "window_wayland.hpp"
#include "gpu_canvas.hpp"
#include "draw_target.hpp"
#include "x11_checked.hpp"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <X11/cursorfont.h>
#include <bit>
#include <chrono>
#include <cmath>
#ifndef CELL_HAS_XI2
#define CELL_HAS_XI2 0
#endif
#if CELL_HAS_XI2
#include <X11/extensions/XInput2.h>
#endif

namespace cell::ui {
namespace {
// Software presentation: sends dirty rectangles as X11 images. Converts
// pixels only when the window's visual is not 32-bit native-order RGB.
class X11ImagePresenter final : public detail::Presenter {
public:
    X11ImagePresenter(Display* display, ::Window window, std::uint32_t gc, Visual* visual, int depth)
        : display_(display), window_(window), gc_(gc), visual_(visual), depth_(depth) {}
    const char* name() const noexcept override { return "X11 image (software)"; }
    bool gpu() const noexcept override { return false; }
    bool resize(int, int) override { return true; }
    bool present(const detail::FrameView& frame, std::span<const detail::PixelRect> dirty) override {
        for (const auto& requested : dirty) {
            const auto rect = detail::intersect(requested, {0, 0, frame.width, frame.height});
            if (rect.empty()) continue;
            auto* first = static_cast<char*>(const_cast<void*>(frame.pixels)) + std::size_t(rect.y) * std::size_t(frame.stride) + std::size_t(rect.x) * 4;
            // Embedded children inherit their parent's visual/depth. A plugin
            // host can use ARGB32 even when the desktop root is RGB24.
            auto* image = XCreateImage(display_, visual_, unsigned(depth_), ZPixmap, 0, first, unsigned(rect.width), unsigned(rect.height), 32, int(frame.stride));
            if (!image) continue;
            struct Release { XImage* image; ~Release() { image->data = nullptr; XDestroyImage(image); } } release{image};
            const int nativeOrder = std::endian::native == std::endian::little ? LSBFirst : MSBFirst;
            const bool direct = image->bits_per_pixel == 32 && image->byte_order == nativeOrder &&
                visual_->red_mask == 0xff0000 && visual_->green_mask == 0xff00 && visual_->blue_mask == 0xff;
            if (!direct) {
                // Describe a tightly packed destination for the converted rows.
                // The first image aliases the surface: detach it before freeing.
                image->data = nullptr;
                XDestroyImage(image);
                release.image = image = XCreateImage(display_, visual_, unsigned(depth_), ZPixmap, 0, nullptr, unsigned(rect.width), unsigned(rect.height), 32, 0);
                if (!image) return false;
                converted_.resize(std::size_t(image->bytes_per_line) * std::size_t(rect.height));
                image->data = reinterpret_cast<char*>(converted_.data());
                const auto channel = [](unsigned value, unsigned long mask) {
                    if (!mask) return 0UL;
                    const auto shift = std::countr_zero(mask); const auto maximum = mask >> shift;
                    return static_cast<unsigned long>((std::uint64_t(value) * maximum + 127) / 255) << shift;
                };
                for (int y = 0; y < rect.height; ++y) {
                    const auto* row = reinterpret_cast<const std::uint32_t*>(first + std::size_t(y) * std::size_t(frame.stride));
                    for (int x = 0; x < rect.width; ++x) {
                        const auto pixel = row[x];
                        XPutPixel(image, x, y, channel((pixel >> 16) & 255, visual_->red_mask) | channel((pixel >> 8) & 255, visual_->green_mask) | channel(pixel & 255, visual_->blue_mask));
                    }
                }
            }
            if (!checked::putImage(display_, window_, gc_, image, rect.x, rect.y)) return false;
        }
        return true;
    }
private:
    Display* display_; ::Window window_; std::uint32_t gc_; Visual* visual_; int depth_;
    std::vector<unsigned char> converted_;
};
}

struct Window::Impl {
    Editor& editor;Surface surface;
    Display* display{};::Window handle{};std::uint32_t gc{};Atom closeAtom{};bool xi2{};int xiOpcode{};
    Visual*visual{};int depth{};
    WindowPresentation requestedPresentation=WindowPresentation::automatic;
    std::unique_ptr<detail::Presenter> presenter;detail::DirtyRegion region;WindowPresentationStats stats;detail::LayerCompositor layers;
    detail::FramePacing pacing;std::chrono::steady_clock::time_point refreshRead{};
    // Re-reads the monitor's refresh rate, at most once a second (moves and
    // resizes arrive in bursts).
    void readRefresh(bool force){const auto now=std::chrono::steady_clock::now();if(!force&&now-refreshRead<std::chrono::seconds(1))return;refreshRead=now;
        if(handle)pacing.refresh=detail::x11RefreshRate(display,handle);pacing.record(stats);}
    // AT-SPI (Orca). Null unless accessibility is on for this session.
    std::unique_ptr<detail::AtspiBridge> accessibility;bool keyboardFocus{};
    detail::SystemAccessibilityWatch systemSettings;
    ::Window embedParent{};std::array<bool,256> forwardedKeys{};
    bool alive=true,dirty=true,visible{},requestedVisible{},closePending{};unsigned dispatchDepth{};unsigned long lastClick{};int lastClickX{},lastClickY{};
    explicit Impl(Editor& e):editor(e) {
        editor.invalidate=[this]{dirty=true;};
        editor.invalidateArea=[this](Rect area){region.add(detail::devicePixels(area,contentScale,surface.width(),surface.height()));};
    }
    // Experimental (CELL_UI_CANVAS=gpu): the editor is drawn by the GPU
    // canvas straight into an OpenGL framebuffer, then blitted to the window.
    // Top-level windows in a Wayland session (see window_wayland.hpp).
    std::unique_ptr<detail::WaylandWindow> wayland;
    struct GpuCanvas{std::unique_ptr<detail::GlxContext> context;std::unique_ptr<detail::GpuRenderer> renderer;
        // The renderer frees its GL objects in its own context.
        ~GpuCanvas(){if(context&&renderer)context->makeCurrent();renderer.reset();}};
    std::unique_ptr<GpuCanvas> gpuCanvas;
    bool startGpuCanvas(){
        const char* requested=std::getenv("CELL_UI_CANVAS");if(!requested||std::strcmp(requested,"gpu")!=0)return false;
        std::string failure;auto canvas=std::make_unique<GpuCanvas>();
        canvas->context=detail::GlxContext::forWindow(display,handle,failure);
        if(canvas->context){canvas->context->setSwapInterval(0);canvas->renderer=std::make_unique<detail::GpuRenderer>(canvas->context->functions());
            if(!canvas->renderer->ready())failure=canvas->renderer->error();else if(!canvas->renderer->resize(surface.width(),surface.height()))failure=canvas->renderer->error();}
        if(!canvas->renderer||!failure.empty()){stats.fallbackReason="GPU canvas unavailable: "+failure;return false;}
        gpuCanvas=std::move(canvas);stats.backend=std::string("OpenGL canvas (")+gpuCanvas->renderer->renderer()+")";stats.gpu=true;dirty=true;return true;
    }
    void paintGpu(bool frameChanged){
        auto& g=*gpuCanvas;if(!g.context->makeCurrent()){gpuCanvas.reset();useSoftware("the GPU canvas context was lost");return;}
        const int w=surface.width(),h=surface.height();
        if(g.renderer->width()!=w||g.renderer->height()!=h){if(!g.renderer->resize(w,h)){gpuCanvas.reset();useSoftware("the GPU canvas could not resize");return;}dirty=true;}
        detail::DirtyRegion changed;changed.setBounds(w,h);
        if(dirty||frameChanged)changed.addAll();else for(const auto& r:region.rects())changed.add(r);
        // Layers repaint their rectangle (background included) on the GPU.
        const auto refreshed=editor.takeLayerRefreshes();
        for(const auto id:refreshed)for(const auto& layer:editor.layers())if(layer.id==id)changed.add(detail::layerPixels(layer.bounds,contentScale,w,h));
        region.clear();dirty=false;
        if(changed.empty())return;
        const detail::FrameClock paintClock;
        std::array<detail::PixelRect,detail::DirtyRegion::capacity> storage{};const auto rects=changed.paintPlan(storage);
        const Rect bounds{0,0,w/contentScale,h/contentScale};
        for(const auto& r:rects){
            detail::GpuTarget target(*g.renderer);target.setDeviceClip({double(r.x),double(r.y),double(r.right()),double(r.bottom())});
            detail::paintTarget(target,[&](Canvas& c){c.scale(contentScale,contentScale);paintWithLayers(c,editor,bounds);});
        }
        g.renderer->endFrame();
        const double paintMilliseconds=paintClock.elapsedMilliseconds();
        if(!alive||closePending)return;
        const detail::FrameClock presentClock;
        const auto& gl=g.context->functions();
        gl.BindFramebuffer(detail::gl::READ_FRAMEBUFFER,g.renderer->framebuffer());gl.BindFramebuffer(detail::gl::DRAW_FRAMEBUFFER,0);
        gl.BlitFramebuffer(0,0,w,h,0,0,w,h,detail::gl::COLOR_BUFFER_BIT,detail::gl::NEAREST);
        g.context->swapBuffers();
        if(!refreshed.empty()&&!(rects.size()==1&&rects[0]==detail::PixelRect{0,0,w,h}))++stats.layerOnlyFrames;
        detail::recordFrame(stats,!(rects.size()==1&&rects[0]==detail::PixelRect{0,0,w,h}),paintMilliseconds,presentClock.elapsedMilliseconds(),rects);
    }
    void useSoftware(std::string reason){
        presenter=std::make_unique<X11ImagePresenter>(display,handle,gc,visual,depth);
        stats.backend=presenter->name();stats.gpu=false;
        if(!reason.empty())stats.fallbackReason=std::move(reason);
        dirty=true;
    }
    void createPresenter(){
        presenter.reset();gpuCanvas.reset();stats=WindowPresentationStats{};
        const auto mode=detail::resolvePresentation(requestedPresentation);
        if(mode!=WindowPresentation::software&&startGpuCanvas())return;
        if(mode!=WindowPresentation::software){
            std::string failure;
            presenter=detail::createGlxPresenter(display,handle,surface.width(),surface.height(),failure);
            if(presenter){stats.backend=presenter->name();stats.gpu=true;dirty=true;return;}
            useSoftware((mode==WindowPresentation::gpu?"GPU presentation was requested but ":"GPU presentation unavailable: ")+failure);
            return;
        }
        useSoftware({});
    }
    void resizeSurface(int width,int height){
        surface.resize(width,height);region.setBounds(width,height);dirty=true;
        if(gpuCanvas)return;  // the GPU target follows the surface size in paintGpu
        if(presenter&&!presenter->resize(width,height))useSoftware(std::string(presenter->name())+" could not resize to "+std::to_string(width)+"x"+std::to_string(height));
    }
    double contentScale=1;
    unsigned long resizeRequestSerial{};
    bool resizePending{};
    std::chrono::steady_clock::time_point resizeDeadline{};
    bool pointerGrabbed{};int pointerDevice{};Cursor cursor{};int cursorType=-1;
    std::chrono::steady_clock::time_point focusRequestUntil{};
    void pointer(PointerEvent event,unsigned modifiers=0){event.position=logicalPoint(event.position,contentScale);event.control=bool(modifiers&ControlMask);event.alt=bool(modifiers&Mod1Mask);event.command=bool(modifiers&Mod4Mask);editor.pointer(event);}
    void releasePointer(){if(!display)return;
#if CELL_HAS_XI2
        if(pointerDevice){checked::xiUngrab(display,pointerDevice,CurrentTime);pointerDevice=0;}
#endif
        if(pointerGrabbed){::cell::ui::checked::ungrabPointer(display,CurrentTime);pointerGrabbed=false;}}
    void updateCursor(){const int type=editor.pointerCursor();if(type==cursorType||!display||!handle)return;const unsigned shape=type==2?XC_watch:type==3?XC_xterm:type==4?XC_crosshair:type==5?XC_plus:type==6?XC_hand2:type==7?XC_fleur:type==8?XC_sb_h_double_arrow:type==9?XC_sb_v_double_arrow:type>=10?XC_fleur:XC_left_ptr;auto next=::cell::ui::checked::createCursor(display,shape);::cell::ui::checked::defineCursor(display,handle,next);if(cursor)::cell::ui::checked::freeCursor(display,cursor);cursor=next;cursorType=type;}

    void focusIfViewable(){
        // Mapping a managed window is asynchronous. A queued pointer event can
        // also outlive a hide request, so our desired visibility is insufficient
        // to decide whether XSetInputFocus is legal on the server.
        if(!display||!handle||!visible)return;
        XWindowAttributes attributes{};
        if(::cell::ui::checked::attributes(display,handle,&attributes)&&attributes.map_state==IsViewable){
            focusRequestUntil=embedParent?std::chrono::steady_clock::now()+std::chrono::seconds(1):std::chrono::steady_clock::time_point{};
            ::cell::ui::checked::setInputFocus(display,handle,RevertToParent,CurrentTime);
        }
    }
    bool pointerFocusInHostAncestor(::Window focused){
        if(!embedParent||focused==None||focused==PointerRoot||focused==handle)return false;
        // Query our own ancestor chain before following the pointer. An
        // unrelated active application must never be treated as our host.
        ::Window at=handle;bool ancestor=false;
        for(unsigned n=0;n<64;++n){
            ::Window root{},parent{},*children{};unsigned count{};
            const bool okay=::cell::ui::checked::queryTree(display,at,&root,&parent,&children,&count);if(children)XFree(children);
            if(!okay||!parent||parent==at)break;
            if(parent==focused){ancestor=true;break;}
            if(parent==root)break;at=parent;
        }
        if(!ancestor)return false;
        at=focused;
        for(unsigned n=0;n<64;++n){
            ::Window root{},child{};int rootX{},rootY{},x{},y{};unsigned mask{};
            if(!::cell::ui::checked::queryPointer(display,at,&root,&child,&rootX,&rootY,&x,&y,&mask)||!child)return false;
            if(child==handle)return true;at=child;
        }
        return false;
    }

    void forwardKey(XEvent event){
        if(!embedParent)return;event.xkey.window=embedParent;event.xkey.subwindow=None;
        ::cell::ui::checked::sendEvent(display,embedParent,True,event.type==KeyPress?KeyPressMask:KeyReleaseMask,&event);XFlush(display);
    }
    ~Impl(){close();}
    void close() {
        editor.nativeWindowHandle=0;
        if(dispatchDepth){closePending=true;visible=false;return;}
        closePending=false;
        if(display) {
            releasePointer();if(cursor){::cell::ui::checked::freeCursor(display,cursor);cursor=0;cursorType=-1;}
            // GPU resources reference the window; release them first.
            gpuCanvas.reset();presenter.reset();accessibility.reset();keyboardFocus=false;
            if(gc)checked::freeGC(display,gc);
            if(handle){native::unregisterDropTarget(handle);checked::destroyWindow(display,handle);}
            XCloseDisplay(display);
        }
        display=nullptr;handle=0;gc=0;visual=nullptr;depth=0;visible=false;requestedVisible=false;focusRequestUntil={};
    }
#if CELL_HAS_XI2
    bool selectTouch(){
        int event{},error{},major=2,minor=2;if(!XQueryExtension(display,"XInputExtension",&xiOpcode,&event,&error)||XIQueryVersion(display,&major,&minor)!=Success||major<2||(major==2&&minor<2))return false;
        unsigned char mask[XIMaskLen(XI_LASTEVENT)]{};for(int type:{XI_TouchBegin,XI_TouchUpdate,XI_TouchEnd,XI_ButtonPress,XI_ButtonRelease,XI_Motion})XISetMask(mask,type);
        XIEventMask selection{XIAllMasterDevices,int(sizeof(mask)),mask};return checked::xiSelect(display,handle,XIAllMasterDevices,{mask,sizeof(mask)});
    }
    void xiPointer(const XIDeviceEvent& event,int type){
        const Point at{event.event_x,event.event_y};const bool fine=bool(event.mods.effective&ShiftMask);
        if(type==XI_TouchBegin||type==XI_TouchUpdate||type==XI_TouchEnd){if(type==XI_TouchBegin)focusIfViewable();const PointerIdentity id{(std::uint64_t(std::uint32_t(event.sourceid))<<32)|std::uint32_t(event.detail),PointerKind::touch};pointer({type==XI_TouchBegin?PointerAction::down:type==XI_TouchEnd?PointerAction::up:PointerAction::move,at,0,fine,false,id},event.mods.effective);return;}
        if(event.flags&XIPointerEmulated)return;
        if(type==XI_Motion){pointer({PointerAction::move,at,0,fine},event.mods.effective);return;}
        if(event.detail==Button4||event.detail==Button5){if(type==XI_ButtonPress)pointer({PointerAction::wheel,at,event.detail==Button4?1.:-1.,fine},event.mods.effective);return;}
        if(event.detail==Button3){if(type==XI_ButtonPress){focusIfViewable();pointer({PointerAction::context,at,0,fine},event.mods.effective);}return;}
        if(event.detail!=Button1&&event.detail!=Button2)return;const bool down=type==XI_ButtonPress,reset=down&&event.time-lastClick<300&&std::abs(at.x-lastClickX)<5&&std::abs(at.y-lastClickY)<5;
        if(down){lastClick=event.time;lastClickX=int(at.x);lastClickY=int(at.y);focusIfViewable();}if(down){unsigned char mask[XIMaskLen(XI_LASTEVENT)]{};for(int kind:{XI_ButtonPress,XI_ButtonRelease,XI_Motion})XISetMask(mask,kind);XIEventMask events{event.deviceid,int(sizeof(mask)),mask};if(checked::xiGrab(display,event.deviceid,handle,event.time,{mask,sizeof(mask)})==GrabSuccess)pointerDevice=event.deviceid;}else releasePointer();PointerEvent out{down?PointerAction::down:PointerAction::up,at,0,fine,reset};out.button=event.detail==Button2?PointerButton::middle:PointerButton::primary;pointer(out,event.mods.effective);
    }
#endif
    void paint(bool frameChanged) {
        if(gpuCanvas){paintGpu(frameChanged);return;}
        const detail::PixelRect whole{0,0,surface.width(),surface.height()};
        std::array<detail::PixelRect,detail::DirtyRegion::capacity> plan{};
        std::span<const detail::PixelRect> rects;
        const bool full=dirty||frameChanged;
        if(full){plan[0]=whole;rects={plan.data(),1};}
        else if(!region.empty()){
            std::array<detail::PixelRect,detail::DirtyRegion::capacity> storage{};
            const auto planned=region.paintPlan(storage);
            std::copy(planned.begin(),planned.end(),plan.begin());rects={plan.data(),planned.size()};
        }
        // Invalidations issued while painting belong to the next frame.
        region.clear();dirty=false;
        const detail::FrameClock paintClock;
        detail::DirtyRegion changed;changed.setBounds(surface.width(),surface.height());
        const auto drawn=layers.paint(surface,editor,contentScale,rects,changed);
        const double paintMilliseconds=paintClock.elapsedMilliseconds();
        if(changed.empty())return;
        stats.layerPaints+=drawn.layersDrawn;if(!drawn.painted)++stats.layerOnlyFrames;
        rects=changed.rects();
        if(!alive||closePending)return;
        if(!presenter)createPresenter();
        const detail::FrameView frame{surface.pixels(),surface.stride(),surface.width(),surface.height()};
        const detail::FrameClock presentClock;
        bool presented=presenter->present(frame,rects);
        if(!presented&&presenter->gpu()){
            // A GPU failure (lost device, vanished drawable, driver error)
            // must never leave the editor blank: continue in software.
            useSoftware(std::string(presenter->name())+" failed while presenting");
            rects={&whole,1};presented=presenter->present(frame,rects);dirty=false;
        }
        if(!presented){closePending=true;return;}
        detail::recordFrame(stats,!full&&!(rects.size()==1&&rects[0]==whole),paintMilliseconds,presentClock.elapsedMilliseconds(),rects);
        if(!alive||closePending)return;XFlush(display);
    }
};
Window::Window(Editor& e):impl_(std::make_shared<Impl>(e)){}
Window::~Window(){impl_->editor.nativeWindowHandle=0;impl_->alive=false;impl_->editor.invalidate={};impl_->editor.invalidateArea={};impl_->close();}
bool Window::open(std::uintptr_t parent,int width,int height) {
    auto lifetime=impl_;auto& p=*lifetime;if(p.handle||(p.wayland&&p.wayland->isOpen())||width<1||height<1||width>8192||height>8192)return false;
    // Hosts embed into X11 windows; only parentless windows may use Wayland.
    if(!parent&&detail::WaylandWindow::preferred()){
        p.wayland=std::make_unique<detail::WaylandWindow>(p.editor);std::string reason;
        if(p.wayland->open(width,height,reason))return true;
        p.wayland.reset();p.stats.fallbackReason="Wayland: "+reason;
        p.editor.invalidate=[raw=&p]{raw->dirty=true;};
        p.editor.invalidateArea=[raw=&p](Rect area){raw->region.add(detail::devicePixels(area,raw->contentScale,raw->surface.width(),raw->surface.height()));};
    }
    p.display=XOpenDisplay(nullptr);if(!p.display)return false;
    p.embedParent=::Window(parent);p.forwardedKeys.fill(false);p.resizeRequestSerial=0;p.resizePending=false;p.handle=checked::createWindow(p.display,parent?::Window(parent):DefaultRootWindow(p.display),unsigned(width),unsigned(height));
    if(!p.handle){p.close();return false;}
    XWindowAttributes attributes{};
    if(!::cell::ui::checked::attributes(p.display,p.handle,&attributes)||!attributes.visual||attributes.visual->c_class!=TrueColor){p.close();return false;}
    p.visual=attributes.visual;p.depth=attributes.depth;
    p.gc=checked::createGC(p.display,p.handle);
    #if CELL_HAS_XI2
    p.xi2=p.selectTouch();
#endif
    ::cell::ui::checked::selectInput(p.display,p.handle,ExposureMask|StructureNotifyMask|KeyPressMask|KeyReleaseMask|FocusChangeMask|(p.xi2?0:ButtonPressMask|ButtonReleaseMask|PointerMotionMask));
    Bool repeatSupported{};XkbSetDetectableAutoRepeat(p.display,True,&repeatSupported);
    p.closeAtom=XInternAtom(p.display,"WM_DELETE_WINDOW",False);::cell::ui::checked::wmProtocols(p.display,p.handle,&p.closeAtom,1);
    native::registerDropTarget(p.display,p.handle,p.editor);p.editor.nativeWindowHandle=p.handle;::cell::ui::checked::storeName(p.display,p.handle,p.editor.title());p.surface.resize(width,height);p.region.setBounds(width,height);p.createPresenter();p.dirty=true;p.readRefresh(true);
    {std::string reason;p.accessibility=detail::AtspiBridge::create(p.display,p.handle,p.editor,reason);}
    p.systemSettings.forget();p.systemSettings.refresh(p.editor);
    return true;
}
void Window::close(){if(impl_->wayland){impl_->wayland->close();impl_->wayland.reset();return;}auto lifetime=impl_;if(lifetime->alive)lifetime->editor.visibility(false);lifetime->close();}
void Window::setPosition(int x,int y){if(impl_->wayland)return;  // Wayland windows do not choose their position
auto lifetime=impl_;auto&p=*lifetime;if(p.display&&p.handle)::cell::ui::checked::moveWindow(p.display,p.handle,x,y);}
void Window::setSizeLimits(int minW,int minH,int maxW,int maxH){if(impl_->wayland){impl_->wayland->setSizeLimits(minW,minH,maxW,maxH);return;}auto lifetime=impl_;auto&p=*lifetime;if(!p.display||!p.handle)return;XSizeHints hints{};hints.flags=PMinSize|PMaxSize;hints.min_width=std::max(1,minW);hints.min_height=std::max(1,minH);hints.max_width=std::max(hints.min_width,maxW);hints.max_height=std::max(hints.min_height,maxH);::cell::ui::checked::sizeHints(p.display,p.handle,&hints);}
void Window::show(bool visible) {
    if(impl_->wayland){impl_->wayland->show(visible);return;}
    auto lifetime=impl_;auto& p=*lifetime;if(!p.handle)return;
    p.requestedVisible=visible;
    if(visible)::cell::ui::checked::mapWindow(p.display,p.handle);
    else if(p.embedParent)::cell::ui::checked::unmapWindow(p.display,p.handle);
    // Managed top-level windows must also notify the window manager when the
    // client withdraws. A bare unmap can lose a rapid reopen while the first
    // MapRequest is still waiting in the manager's event queue.
    else ::cell::ui::checked::withdrawWindow(p.display,p.handle,DefaultScreen(p.display));
    if(!visible){p.visible=false;p.focusRequestUntil={};}p.dirty=true;XFlush(p.display);
    p.editor.visibility(visible);
}
bool Window::resize(int width,int height) {
    if(impl_->wayland)return impl_->wayland->resize(width,height);
    auto lifetime=impl_;auto& p=*lifetime;if(!p.handle||width<1||height<1||width>8192||height>8192)return false;
    // Layout can reflect a native resize back through DocumentWindow. An
    // unchanged size needs neither another server request nor a raster change.
    if(p.surface.width()==width&&p.surface.height()==height)return true;
    p.resizeRequestSerial=checked::resizeWindow(p.display,p.handle,unsigned(width),unsigned(height));if(!p.resizeRequestSerial)return false;
    p.resizePending=true;p.resizeDeadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
    p.resizeSurface(width,height);return true;
}
void Window::poll() {
    if(impl_->wayland){auto lifetime=impl_;lifetime->wayland->poll();return;}
    auto lifetime=impl_;auto& p=*lifetime;if(!p.handle||!p.alive)return;
    native::pollTransfers();
    ++p.dispatchDepth;struct Dispatch{Impl&p;~Dispatch(){if(--p.dispatchDepth==0&&p.closePending)p.close();}}dispatch{p};
    while(p.handle&&p.alive&&!p.closePending&&XPending(p.display)) {
        XEvent event{};XNextEvent(p.display,&event);
        if(event.type==DestroyNotify&&event.xdestroywindow.window==p.handle){native::unregisterDropTarget(p.handle);p.handle=0;p.closePending=true;p.editor.visibility(false);return;}
        if(native::handleDropEvent(p.display,event,p.editor))continue;
#if CELL_HAS_XI2
        if(p.xi2&&event.type==GenericEvent&&event.xcookie.extension==p.xiOpcode&&XGetEventData(p.display,&event.xcookie)){
            const int type=event.xcookie.evtype;if(type==XI_TouchBegin||type==XI_TouchUpdate||type==XI_TouchEnd||type==XI_ButtonPress||type==XI_ButtonRelease||type==XI_Motion)p.xiPointer(*static_cast<XIDeviceEvent*>(event.xcookie.data),type);
            XFreeEventData(p.display,&event.xcookie);continue;
        }
#endif
        if(event.type==Expose)p.dirty=true;
        // Settings may have changed while another application was active.
        else if(event.type==FocusIn){p.keyboardFocus=true;p.systemSettings.refresh(p.editor);}
        else if(event.type==FocusOut){
            p.keyboardFocus=false;
            // Moving explicit focus from the host into its pointer-focused
            // child can enqueue NotifyPointer FocusOut immediately before
            // FocusIn. Do not discard the click's edit when the server now
            // explicitly focuses this window. Real losses and keyboard grabs
            // still cancel input, including losses queued before refocusing.
            ::Window focused{};int revert{};
            const bool normal=event.xfocus.mode==NotifyNormal;
            const bool known=normal&&(event.xfocus.detail==NotifyPointer||event.xfocus.detail==NotifyAncestor)&&XGetInputFocus(p.display,&focused,&revert);
            const bool pointerEntry=known&&event.xfocus.detail==NotifyPointer&&focused==p.handle;
            if(!pointerEntry){
                // Some hosts activate their containing frame just after our
                // first pointer focus request. Complete that handoff once,
                // only while the pointer is really in our embedded subtree.
                const bool handoff=known&&event.xfocus.detail==NotifyAncestor&&p.visible&&p.requestedVisible&&
                    std::chrono::steady_clock::now()<p.focusRequestUntil&&p.pointerFocusInHostAncestor(focused);
                p.focusRequestUntil={};
                if(handoff)::cell::ui::checked::setInputFocus(p.display,p.handle,RevertToParent,CurrentTime);
                else {p.releasePointer();p.editor.cancelInput();}
            }
        }
        else if(event.type==MapNotify){
            p.visible=p.requestedVisible;p.editor.visibility(p.visible);p.dirty=true;
            if(!p.requestedVisible){if(p.embedParent)::cell::ui::checked::unmapWindow(p.display,p.handle);else ::cell::ui::checked::withdrawWindow(p.display,p.handle,DefaultScreen(p.display));XFlush(p.display);}
        }
        else if(event.type==UnmapNotify){p.visible=false;p.focusRequestUntil={};p.editor.visibility(false);}
        else if(event.type==ConfigureNotify) {
            const auto& e=event.xconfigure;
            if(e.window!=p.handle)continue;
            p.readRefresh(false);  // possibly moved to another monitor
            // A queued reply from an earlier resize must not replace the
            // surface geometry the host has already requested more recently.
            if(p.resizeRequestSerial&&event.xany.serial<p.resizeRequestSerial)continue;
            // A manager's reply to an older ConfigureRequest may carry a newer
            // client sequence number: its processing happens on another X11
            // connection. Keep the newest logical size until its actual reply.
            // A denied/constrained request is reconciled below after a short
            // asynchronous acknowledgement interval; the GUI never blocks.
            if(p.resizePending){
                if(e.width==p.surface.width()&&e.height==p.surface.height())p.resizePending=false;
                else continue;
            }
            if(e.width!=p.surface.width()||e.height!=p.surface.height()){
                // Notifications are snapshots. Coalesce them to the server's
                // actual geometry instead of painting an obsolete snapshot.
                XWindowAttributes attributes{};
                if(::cell::ui::checked::attributes(p.display,p.handle,&attributes)&&attributes.width>0&&attributes.height>0&&
                   attributes.width<=8192&&attributes.height<=8192&&
                   (attributes.width!=p.surface.width()||attributes.height!=p.surface.height())){
                    p.editor.cancelInput();p.resizeSurface(attributes.width,attributes.height);p.dirty=true;
                }
            }
        } else if(event.type==ClientMessage&&Atom(event.xclient.data.l[0])==p.closeAtom) {p.editor.visibility(false);p.close();return;}
        else if(event.type==DestroyNotify){p.editor.visibility(false);p.visible=false;p.handle=0;return;}
        else if(event.type==KeyPress||event.type==KeyRelease) {
            if(event.type==KeyPress)p.focusRequestUntil={};
            if(event.type==KeyRelease&&XPending(p.display)){XEvent next{};XPeekEvent(p.display,&next);if(next.type==KeyPress&&next.xkey.keycode==event.xkey.keycode&&next.xkey.time==event.xkey.time)continue;}
            const auto key=XLookupKeysym(&event.xkey,(event.xkey.state&ShiftMask)?1:0);
            unsigned keyModifiers=event.xkey.state;if(event.type==KeyRelease){if(key==XK_Shift_L||key==XK_Shift_R)keyModifiers&=~ShiftMask;if(key==XK_Control_L||key==XK_Control_R)keyModifiers&=~ControlMask;if(key==XK_Alt_L||key==XK_Alt_R)keyModifiers&=~Mod1Mask;if(key==XK_Super_L||key==XK_Super_R)keyModifiers&=~Mod4Mask;}const bool shift=bool(keyModifiers&ShiftMask);const int code=key==XK_Tab||key==XK_ISO_Left_Tab?9:key==XK_Up?keys::up:key==XK_Down?keys::down:key==XK_Left?keys::left:key==XK_Right?keys::right:key==XK_Home?keys::home:key==XK_End?keys::end:key==XK_Menu||(key==XK_F10&&shift)?keys::contextMenu:key==XK_Return||key==XK_KP_Enter?13:key==XK_Escape?27:key==XK_BackSpace?8:key==XK_Delete?127:key==XK_Page_Up?1010:key==XK_Page_Down?1011:key>=XK_F1&&key<=XK_F12?1101+int(key-XK_F1):int(key);
            const KeyEvent keyEvent{code,shift,bool(keyModifiers&ControlMask),bool(keyModifiers&Mod1Mask),bool(keyModifiers&Mod4Mask),false,code>=32&&code<127?char32_t(code):0};
            const auto keycode=std::min(unsigned(event.xkey.keycode),255u);
            if(event.type==KeyRelease){const bool handled=p.editor.keyReleased(keyEvent);if(!p.alive||p.closePending)return;if(p.forwardedKeys[keycode]){p.forwardedKeys[keycode]=false;p.forwardKey(event);}else(void)handled;}
            else if(!p.editor.keyboard(keyEvent)){if(!p.alive||p.closePending)return;p.forwardedKeys[keycode]=true;p.forwardKey(event);}
        } else if(event.type==MotionNotify) {
            p.pointer({PointerAction::move,{double(event.xmotion.x),double(event.xmotion.y)},0,bool(event.xmotion.state&ShiftMask),false},event.xmotion.state);
        } else if(event.type==ButtonPress||event.type==ButtonRelease) {
            const auto& e=event.xbutton;
            if(e.button==Button4||e.button==Button5) {
                if(event.type==ButtonPress)p.pointer({PointerAction::wheel,{double(e.x),double(e.y)},e.button==Button4?1.0:-1.0,bool(e.state&ShiftMask),false},e.state);
            } else if(e.button==Button3&&event.type==ButtonPress) {
                p.focusIfViewable();
                p.pointer({PointerAction::context,{double(e.x),double(e.y)},0,bool(e.state&ShiftMask)},e.state);
            } else if(e.button==Button1||e.button==Button2) {
                const bool down=event.type==ButtonPress;
                const bool reset=down&&e.time-p.lastClick<300&&std::abs(e.x-p.lastClickX)<5&&std::abs(e.y-p.lastClickY)<5;
                if(down){p.lastClick=e.time;p.lastClickX=e.x;p.lastClickY=e.y;p.focusIfViewable();}
                if(down)p.pointerGrabbed=::cell::ui::checked::grabPointer(p.display,p.handle,False,ButtonPressMask|ButtonReleaseMask|PointerMotionMask,GrabModeAsync,GrabModeAsync,None,None,e.time)==GrabSuccess;else p.releasePointer();PointerEvent out{down?PointerAction::down:PointerAction::up,{double(e.x),double(e.y)},0,bool(e.state&ShiftMask),reset};out.button=e.button==Button2?PointerButton::middle:PointerButton::primary;p.pointer(out,e.state);
            }
        }
    }
    if(p.handle&&p.alive&&!p.closePending&&p.resizePending&&std::chrono::steady_clock::now()>=p.resizeDeadline){
        XWindowAttributes attributes{};
        if(::cell::ui::checked::attributes(p.display,p.handle,&attributes)){
            p.resizePending=false;
            if(attributes.width>0&&attributes.height>0&&attributes.width<=8192&&attributes.height<=8192&&
               (attributes.width!=p.surface.width()||attributes.height!=p.surface.height())){
                p.editor.cancelInput();p.resizeSurface(attributes.width,attributes.height);p.dirty=true;
            }
        }
    }
    // The window manager may finish an older withdrawal after a newer show
    // request. Reconcile the requested state with the server until mapping is
    // confirmed; steady visible windows incur no extra query or remap.
    if(p.handle&&p.alive&&!p.closePending&&p.requestedVisible&&!p.visible){
        XWindowAttributes attributes{};
        if(::cell::ui::checked::attributes(p.display,p.handle,&attributes)){
            if(attributes.map_state==IsUnmapped){::cell::ui::checked::mapWindow(p.display,p.handle);XFlush(p.display);}
            else if(attributes.map_state==IsViewable){p.visible=true;p.editor.visibility(true);p.dirty=true;}
        }
    }
    // Data synchronization runs even when native exposes/input already marked
    // the surface dirty. Short-circuiting here freezes data during interaction.
    if(p.visible&&p.alive&&!p.closePending){
        // Hosts call poll from timers of any period; frames follow the pacing.
        if(p.pacing.due(std::chrono::steady_clock::now())){p.updateCursor();const bool changed=p.editor.advanceFrame();if(p.alive&&!p.closePending&&(p.dirty||changed||!p.region.empty()||p.editor.layersPending()))p.paint(changed);}
        if(p.accessibility&&p.alive&&!p.closePending)p.accessibility->poll(p.editor,p.contentScale,p.keyboardFocus);
        if(p.alive&&!p.closePending)for(const auto& message:p.editor.takeAnnouncements())if(p.accessibility)p.accessibility->announce(message);}
}
void Window::setPresentation(WindowPresentation mode){impl_->requestedPresentation=mode;}
WindowPresentationStats Window::presentationStats()const{if(impl_->wayland)return impl_->wayland->presentationStats();return impl_->stats;}
void Window::setFrameRateLimit(double rate){if(impl_->wayland)impl_->wayland->setFrameRateLimit(rate);auto& p=*impl_;p.pacing.limit=std::isfinite(rate)&&rate>=0?rate:60;p.pacing.record(p.stats);}
int Window::frameInterval()const{if(impl_->wayland)return impl_->wayland->frameInterval();return impl_->pacing.intervalMilliseconds();}
bool Window::isOpen()const{if(impl_->wayland)return impl_->wayland->isOpen();return impl_->handle!=0;}
std::uintptr_t Window::nativeHandle()const{if(impl_->wayland)return impl_->wayland->nativeHandle();return impl_->handle;}
bool Window::setContentScaleFactor(double factor){
    if(impl_->wayland)return false;  // the compositor sets the scale
    auto lifetime=impl_;auto& p=*lifetime;if(!validContentScale(factor))return false;if(factor==p.contentScale)return true;
    p.editor.cancelInput();p.contentScale=factor;p.editor.nativeWindowScale=factor;p.dirty=true;return true;
}
double Window::contentScaleFactor()const noexcept{if(impl_->wayland)return impl_->wayland->contentScale();return impl_->contentScale;}
Point Window::toNativePoint(Point point)const{if(impl_->wayland)return point;return nativePoint(point,impl_->contentScale);}
}

namespace cell::ui {bool Window::beginFileDrag(std::span<const std::string>files,bool move){auto lifetime=impl_;auto&p=*lifetime;if(!p.handle||!p.alive)return false;p.releasePointer();if(native::beginFileDrag(p.handle,files,move)){p.editor.cancelInput();return true;}return false;}}
