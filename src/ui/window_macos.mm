#include <cell/ui.hpp>
#include <cell/ui_scaling.hpp>
#include "accessibility.hpp"
#include "presentation.hpp"
#include "presenter_metal.hpp"
#if defined(CELL_MACOS_ZIG_UI)
#import "CellAppKit.hpp"
#else
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>
#endif
#include <algorithm>
#include <array>
#include <memory>
#include <string>

#ifdef CELL_MACOS_VIEW_CLASS
#define CELL_MACOS_JOIN_INNER(left, right) left##right
#define CELL_MACOS_JOIN(left, right) CELL_MACOS_JOIN_INNER(left, right)
#define CellNativeEditorView01 CELL_MACOS_VIEW_CLASS
#define CellAccessibilityElement01 CELL_MACOS_JOIN(CELL_MACOS_VIEW_CLASS, AccessibilityElement)
#endif

@class CellNativeEditorView01;
namespace {
namespace detail=cell::ui::detail;
struct MacState {
    cell::ui::Editor& editor;cell::ui::Surface surface;
    bool open{},standalone{},dirty=true;double contentScale=1;
    // Presentation: Metal when available, CoreGraphics (drawRect) otherwise.
    cell::ui::WindowPresentation requestedPresentation=cell::ui::WindowPresentation::automatic;
    std::unique_ptr<detail::MetalPresenter> metal;detail::DirtyRegion region;cell::ui::WindowPresentationStats stats;detail::LayerCompositor layers;detail::FramePacing pacing;double backing=1;
    // Accessibility stays dormant until an assistive client asks the view.
    detail::AccessibilityModel accessibility;bool accessibilityConnected{};
    detail::SystemAccessibilityWatch systemSettings;unsigned settingsTicks{};
    __strong NSMutableDictionary<NSNumber*,id>* elements=nil;__strong NSArray* children=nil;std::uint64_t childGeneration{};
    explicit MacState(cell::ui::Editor& e):editor(e){}
    double pixelScale()const noexcept{return backing*contentScale;}
    void useSoftware(std::string reason){metal.reset();stats.backend="CoreGraphics (software)";stats.gpu=false;if(!reason.empty())stats.fallbackReason=std::move(reason);dirty=true;}
};
}

// One control as seen by VoiceOver. Reads the latest snapshot on every
// query; NSAccessibility calls arrive on the main thread, so actions are
// performed against the editor directly.
@interface CellAccessibilityElement01 : NSAccessibilityElement
@property(nonatomic,weak) CellNativeEditorView01* owner;
@property(nonatomic,assign) std::uint64_t identity;
@end

@interface CellNativeEditorView01 : NSView<NSWindowDelegate>
@property(nonatomic,assign) void* state;
@property(nonatomic,strong) NSTimer* cellTimer;
- (void)cellAccessibilityUpdate;
- (void)cellReadRefresh;
- (void)cellStartTimer;
- (NSRect)cellPointsForLogical:(cell::ui::Rect)rect;
@end

@implementation CellAccessibilityElement01
- (MacState*)cellState{auto* owner=self.owner;return owner?static_cast<MacState*>(owner.state):nullptr;}
- (bool)cellNode:(detail::AccessibleNode&)node{
    auto* s=[self cellState];if(!s)return false;const auto snapshot=s->accessibility.snapshot();
    const auto* found=snapshot?snapshot->find(self.identity):nullptr;if(!found)return false;node=*found;return true;
}
- (BOOL)isAccessibilityElement{return YES;}
- (NSAccessibilityRole)accessibilityRole{
    detail::AccessibleNode node;if(![self cellNode:node])return NSAccessibilityUnknownRole;
    switch(node.role){
    case cell::ui::ControlInfo::Role::slider:return NSAccessibilitySliderRole;
    case cell::ui::ControlInfo::Role::textbox:return NSAccessibilityTextFieldRole;
    case cell::ui::ControlInfo::Role::button:return node.checkable?NSAccessibilityCheckBoxRole:NSAccessibilityButtonRole;
    case cell::ui::ControlInfo::Role::choice:return NSAccessibilityRadioButtonRole;
    case cell::ui::ControlInfo::Role::group:return NSAccessibilityGroupRole;
    }
    return NSAccessibilityUnknownRole;
}
- (NSString*)accessibilityLabel{detail::AccessibleNode node;return [self cellNode:node]?[NSString stringWithUTF8String:node.name.c_str()]:nil;}
- (id)accessibilityValue{
    detail::AccessibleNode node;if(![self cellNode:node])return nil;
    if(node.role==cell::ui::ControlInfo::Role::textbox)return [NSString stringWithUTF8String:node.value.c_str()];
    if(node.hasRange)return @(node.current);
    if(node.checkable)return @(node.checked?1:0);
    return node.value.empty()?nil:[NSString stringWithUTF8String:node.value.c_str()];
}
- (NSString*)accessibilityValueDescription{detail::AccessibleNode node;return [self cellNode:node]&&!node.value.empty()?[NSString stringWithUTF8String:node.value.c_str()]:nil;}
- (id)accessibilityMinValue{detail::AccessibleNode node;return [self cellNode:node]&&node.hasRange?@(node.minimum):nil;}
- (id)accessibilityMaxValue{detail::AccessibleNode node;return [self cellNode:node]&&node.hasRange?@(node.maximum):nil;}
- (BOOL)isAccessibilityEnabled{detail::AccessibleNode node;return [self cellNode:node]&&node.enabled;}
- (BOOL)isAccessibilityFocused{detail::AccessibleNode node;auto* owner=self.owner;return owner&&[self cellNode:node]&&node.focused&&owner.window.firstResponder==owner;}
- (id)accessibilityParent{return self.owner;}
- (NSRect)accessibilityFrame{
    detail::AccessibleNode node;auto* owner=self.owner;if(!owner||![self cellNode:node])return NSZeroRect;
    return NSAccessibilityFrameInView(owner,[owner cellPointsForLogical:node.bounds]);
}
- (BOOL)cellPerform:(cell::ui::AccessibleAction)action value:(double)value{
    auto* s=[self cellState];auto* owner=self.owner;if(!s||!owner)return NO;
    const bool handled=s->accessibility.perform(s->editor,self.identity,action,value);
    if(handled){[owner cellAccessibilityUpdate];[owner setNeedsDisplay:YES];}
    return handled;
}
- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector{
    detail::AccessibleNode node;if(![self cellNode:node])return NO;
    if(selector==@selector(accessibilityPerformPress))return node.role==cell::ui::ControlInfo::Role::button||node.role==cell::ui::ControlInfo::Role::choice;
    if(selector==@selector(accessibilityPerformIncrement)||selector==@selector(accessibilityPerformDecrement))return node.role==cell::ui::ControlInfo::Role::slider;
    if(selector==@selector(setAccessibilityValue:))return node.hasRange||node.role==cell::ui::ControlInfo::Role::textbox;
    return [super isAccessibilitySelectorAllowed:selector];
}
- (BOOL)accessibilityPerformPress{return [self cellPerform:cell::ui::AccessibleAction::activate value:0];}
- (BOOL)accessibilityPerformIncrement{return [self cellPerform:cell::ui::AccessibleAction::increment value:0];}
- (BOOL)accessibilityPerformDecrement{return [self cellPerform:cell::ui::AccessibleAction::decrement value:0];}
- (void)setAccessibilityValue:(id)value{
    detail::AccessibleNode node;if(![self cellNode:node])return;
    if([value isKindOfClass:NSNumber.class]){[self cellPerform:cell::ui::AccessibleAction::setValue value:[value doubleValue]];return;}
    if([value isKindOfClass:NSString.class]){if(const auto parsed=detail::parseAccessibleValue(node,[value UTF8String]))[self cellPerform:cell::ui::AccessibleAction::setValue value:*parsed];}
}
- (void)setAccessibilityFocused:(BOOL)focused{
    if(!focused)return;auto* owner=self.owner;if(owner)[owner.window makeFirstResponder:owner];
    [self cellPerform:cell::ui::AccessibleAction::focus value:0];
}
@end

@implementation CellNativeEditorView01
- (BOOL)isFlipped{return YES;}
- (BOOL)acceptsFirstResponder{return YES;}
- (NSRect)cellPointsForLogical:(cell::ui::Rect)rect{
    auto* s=static_cast<MacState*>(self.state);const double scale=s?s->contentScale:1;
    return NSMakeRect(rect.x*scale,rect.y*scale,rect.width*scale,rect.height*scale);
}
// Metal presents from updateLayer; the CoreGraphics fallback uses drawRect.
- (BOOL)wantsUpdateLayer{auto* s=static_cast<MacState*>(self.state);return s&&s->metal;}
- (void)updateLayer{[self cellRender:YES];}
- (void)drawRect:(NSRect)rect{(void)rect;[self cellRender:NO];}
- (void)cellRender:(BOOL)viaLayer {
    auto* s=static_cast<MacState*>(self.state);if(!s)return;
    const CGFloat scale=self.window.backingScaleFactor>0?self.window.backingScaleFactor:1;
    const int width=int(self.bounds.size.width*scale),height=int(self.bounds.size.height*scale);
    if(width<1||height<1||width>8192||height>8192)return;
    if(s->surface.width()!=width||s->surface.height()!=height||s->backing!=scale){
        s->editor.cancelInput();s->surface.resize(width,height);s->region.setBounds(width,height);s->backing=scale;s->dirty=true;
        if(s->metal&&!s->metal->resize(width,height))s->useSoftware(std::string(s->metal->name())+" could not resize");
    }
    const detail::PixelRect whole{0,0,width,height};
    std::array<detail::PixelRect,detail::DirtyRegion::capacity> plan{};std::span<const detail::PixelRect> rects;
    const bool full=s->editor.advanceFrame()||s->dirty;
    if(full){plan[0]=whole;rects={plan.data(),1};}
    else if(!s->region.empty()){std::array<detail::PixelRect,detail::DirtyRegion::capacity> storage{};const auto planned=s->region.paintPlan(storage);std::copy(planned.begin(),planned.end(),plan.begin());rects={plan.data(),planned.size()};}
    s->region.clear();s->dirty=false;
    const detail::FrameClock paintClock;
    detail::DirtyRegion changedArea;changedArea.setBounds(width,height);
    const auto drawn=s->layers.paint(s->surface,s->editor,s->pixelScale(),rects,changedArea);
    const double paintMilliseconds=paintClock.elapsedMilliseconds();
    if(!changedArea.empty()){rects=changedArea.rects();s->stats.layerPaints+=drawn.layersDrawn;if(!drawn.painted)++s->stats.layerOnlyFrames;}
    const detail::FrameView frame{s->surface.pixels(),s->surface.stride(),width,height};
    const detail::FrameClock presentClock;
    if(viaLayer&&s->metal){
        s->metal->layout(self.bounds.size.width,self.bounds.size.height,scale);
        if(!s->metal->present(frame,rects)){
            // Never leave the editor blank: continue with CoreGraphics.
            s->useSoftware(std::string(s->metal->name())+" failed while presenting");
            [self setNeedsDisplay:YES];return;
        }
        if(!rects.empty())detail::recordFrame(s->stats,!(rects.size()==1&&rects[0]==whole),paintMilliseconds,presentClock.elapsedMilliseconds(),rects);
        return;
    }
    if(viaLayer)return;
    // CoreGraphics: AppKit clips the context to the invalidated area.
    CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider=CGDataProviderCreateWithData(nullptr,s->surface.pixels(),size_t(s->surface.stride())*height,nullptr);
    CGImageRef image=CGImageCreate(width,height,8,32,size_t(s->surface.stride()),space,
        CGBitmapInfo(kCGBitmapByteOrder32Little|kCGImageAlphaPremultipliedFirst),provider,nullptr,false,kCGRenderingIntentDefault);
    CGContextRef context=NSGraphicsContext.currentContext.CGContext;
    CGContextSaveGState(context);CGContextTranslateCTM(context,0,self.bounds.size.height);CGContextScaleCTM(context,1,-1);
    CGContextDrawImage(context,CGRectMake(0,0,self.bounds.size.width,self.bounds.size.height),image);CGContextRestoreGState(context);
    CGImageRelease(image);CGDataProviderRelease(provider);CGColorSpaceRelease(space);
    if(!rects.empty())detail::recordFrame(s->stats,!(rects.size()==1&&rects[0]==whole),paintMilliseconds,presentClock.elapsedMilliseconds(),rects);
}
- (void)cellReadRefresh{
    auto* s=static_cast<MacState*>(self.state);if(!s)return;
    NSScreen* screen=self.window.screen?:NSScreen.mainScreen;
    // maximumFramesPerSecond: macOS 12+. ProMotion reports 120.
    s->pacing.refresh=[screen respondsToSelector:@selector(maximumFramesPerSecond)]?double(screen.maximumFramesPerSecond):0;
    s->pacing.record(s->stats);
}
- (void)cellStartTimer{
    auto* s=static_cast<MacState*>(self.state);if(!s)return;
    [self cellReadRefresh];
    [self.cellTimer invalidate];
    self.cellTimer=[NSTimer timerWithTimeInterval:1./s->pacing.rate() target:self selector:@selector(cellTick:) userInfo:nil repeats:YES];
    // Small tolerance lets macOS coalesce wake-ups without visible jitter.
    self.cellTimer.tolerance=.1/s->pacing.rate();
    [[NSRunLoop mainRunLoop]addTimer:self.cellTimer forMode:NSRunLoopCommonModes];
}
- (void)cellTick:(NSTimer*)timer {
    (void)timer;auto* s=static_cast<MacState*>(self.state);if(!s||self.hidden||!self.window.visible)return;
    // Remember a tick's change: the render's own tick may report none.
    if(s->editor.advanceFrame())s->dirty=true;
    if(s->dirty||!s->region.empty()||s->editor.layersPending())[self setNeedsDisplay:YES];
    [self cellAccessibilityUpdate];
    for(const auto& message:s->editor.takeAnnouncements()){
        NSString* text=[NSString stringWithUTF8String:message.text.c_str()];if(!text)continue;
        // Posted on the application, as Apple documents, so VoiceOver speaks
        // it whichever element has focus.
        NSAccessibilityPostNotificationWithUserInfo(NSApp?(id)NSApp:(id)self,NSAccessibilityAnnouncementRequestedNotification,
            @{NSAccessibilityAnnouncementKey:text,NSAccessibilityPriorityKey:@(message.politeness==cell::ui::Editor::Politeness::assertive?NSAccessibilityPriorityHigh:NSAccessibilityPriorityMedium)});
    }
    // Accessibility settings and the screen's refresh rate (the window may
    // have moved to another display): cheap reads, every two seconds or so.
    if(++s->settingsTicks>=unsigned(2*s->pacing.rate())){s->settingsTicks=0;s->systemSettings.refresh(s->editor);
        const double before=s->pacing.rate();[self cellReadRefresh];if(s->pacing.rate()!=before)[self cellStartTimer];}
}

// The view is the editor's accessibility container.
- (void)cellAccessibilityConnect{
    auto* s=static_cast<MacState*>(self.state);if(!s||s->accessibilityConnected)return;
    s->accessibilityConnected=true;s->elements=[NSMutableDictionary dictionary];s->accessibility.refresh(s->editor,s->contentScale);
}
- (NSArray*)cellChildren{
    auto* s=static_cast<MacState*>(self.state);if(!s)return [NSArray array];
    [self cellAccessibilityConnect];
    const auto snapshot=s->accessibility.snapshot();if(!snapshot)return [NSArray array];
    if(s->children&&s->childGeneration==snapshot->generation)return s->children;
    // Reuse element objects by identity so VoiceOver keeps its place.
    NSMutableArray* next=[NSMutableArray arrayWithCapacity:snapshot->nodes.size()];
    NSMutableDictionary<NSNumber*,id>* kept=[NSMutableDictionary dictionaryWithCapacity:snapshot->nodes.size()];
    for(const auto& node:snapshot->nodes){
        NSNumber* key=@(node.identity);CellAccessibilityElement01* element=s->elements[key];
        if(!element){element=[[CellAccessibilityElement01 alloc]init];element.owner=self;element.identity=node.identity;}
        kept[key]=element;[next addObject:element];
    }
    s->elements=kept;s->children=next;s->childGeneration=snapshot->generation;return next;
}
- (id)cellElement:(std::uint64_t)identity{[self cellChildren];auto* s=static_cast<MacState*>(self.state);return s?s->elements[@(identity)]:nil;}
- (void)cellAccessibilityUpdate{
    auto* s=static_cast<MacState*>(self.state);if(!s||!s->accessibilityConnected)return;
    const auto events=s->accessibility.refresh(s->editor,s->contentScale);
    for(const auto& event:events){
        if(event.change==detail::AccessibilityChange::structure){[self cellChildren];NSAccessibilityPostNotification(self,NSAccessibilityLayoutChangedNotification);continue;}
        if(!event.identity){if(event.change==detail::AccessibilityChange::name)NSAccessibilityPostNotification(self,NSAccessibilityTitleChangedNotification);continue;}
        id element=[self cellElement:event.identity];if(!element)continue;
        switch(event.change){
        case detail::AccessibilityChange::focus:if(self.window.firstResponder==self)NSAccessibilityPostNotification(element,NSAccessibilityFocusedUIElementChangedNotification);break;
        case detail::AccessibilityChange::value:case detail::AccessibilityChange::state:NSAccessibilityPostNotification(element,NSAccessibilityValueChangedNotification);break;
        case detail::AccessibilityChange::name:NSAccessibilityPostNotification(element,NSAccessibilityTitleChangedNotification);break;
        case detail::AccessibilityChange::bounds:NSAccessibilityPostNotification(element,NSAccessibilityMovedNotification);break;
        case detail::AccessibilityChange::structure:break;
        }
    }
}
- (BOOL)isAccessibilityElement{return YES;}
- (NSAccessibilityRole)accessibilityRole{return NSAccessibilityGroupRole;}
- (NSString*)accessibilityLabel{auto* s=static_cast<MacState*>(self.state);return s?[NSString stringWithUTF8String:s->editor.title()]:nil;}
- (NSArray*)accessibilityChildren{return [self cellChildren];}
- (id)accessibilityHitTest:(NSPoint)point{
    auto* s=static_cast<MacState*>(self.state);if(!s||!self.window)return self;
    [self cellAccessibilityConnect];const auto snapshot=s->accessibility.snapshot();if(!snapshot)return self;
    const NSPoint local=[self convertPoint:[self.window convertPointFromScreen:point] fromView:nil];
    const auto* node=snapshot->hitTest({local.x/s->contentScale,local.y/s->contentScale});
    id element=node?[self cellElement:node->identity]:nil;return element?:self;
}
- (id)accessibilityFocusedUIElement{
    auto* s=static_cast<MacState*>(self.state);if(!s)return self;
    [self cellAccessibilityConnect];const auto snapshot=s->accessibility.snapshot();
    id element=snapshot&&snapshot->focused?[self cellElement:snapshot->focused]:nil;return element?:self;
}
- (void)cellPointer:(NSEvent*)event action:(cell::ui::PointerAction)action {
    auto* s=static_cast<MacState*>(self.state);if(!s)return;
    const NSPoint point=[self convertPoint:event.locationInWindow fromView:nil];
    const double wheel=action==cell::ui::PointerAction::wheel?event.scrollingDeltaY:0;
    s->editor.pointer({action,{point.x/s->contentScale,point.y/s->contentScale},wheel,
        bool(event.modifierFlags&NSEventModifierFlagShift),event.clickCount==2,{},bool(event.modifierFlags&NSEventModifierFlagControl),bool(event.modifierFlags&NSEventModifierFlagOption),bool(event.modifierFlags&NSEventModifierFlagCommand)});
}
- (void)mouseDown:(NSEvent*)event{[self.window makeFirstResponder:self];[self cellPointer:event action:cell::ui::PointerAction::down];}
- (void)rightMouseDown:(NSEvent*)event{[self cellPointer:event action:cell::ui::PointerAction::context];}
- (void)mouseDragged:(NSEvent*)event{[self cellPointer:event action:cell::ui::PointerAction::move];}
- (void)mouseUp:(NSEvent*)event{[self cellPointer:event action:cell::ui::PointerAction::up];}
- (void)scrollWheel:(NSEvent*)event{[self cellPointer:event action:cell::ui::PointerAction::wheel];}
- (BOOL)resignFirstResponder{auto* s=static_cast<MacState*>(self.state);if(s)s->editor.cancelInput();return [super resignFirstResponder];}
- (void)keyDown:(NSEvent*)event{auto* s=static_cast<MacState*>(self.state);if(!s)return;const bool shift=bool(event.modifierFlags&NSEventModifierFlagShift);int key=event.keyCode==48?9:event.keyCode==126?cell::ui::keys::up:event.keyCode==125?cell::ui::keys::down:event.keyCode==123?cell::ui::keys::left:event.keyCode==124?cell::ui::keys::right:event.keyCode==117?cell::ui::keys::deleteKey:event.keyCode==115?cell::ui::keys::home:event.keyCode==119?cell::ui::keys::end:event.keyCode==109&&shift?cell::ui::keys::contextMenu:0;
    NSString* characters=event.charactersIgnoringModifiers;if(!key&&characters.length){key=[characters characterAtIndex:0];if(key==127)key=8;}
    if(!s->editor.keyboard({key,shift,bool(event.modifierFlags&NSEventModifierFlagControl),bool(event.modifierFlags&NSEventModifierFlagOption),bool(event.modifierFlags&NSEventModifierFlagCommand),bool(event.isARepeat)}))[super keyDown:event];}
- (void)keyUp:(NSEvent*)event{auto* s=static_cast<MacState*>(self.state);if(!s)return;NSString* characters=event.charactersIgnoringModifiers;bool handled=false;if(characters.length)handled=s->editor.keyReleased({int([characters characterAtIndex:0]),bool(event.modifierFlags&NSEventModifierFlagShift),bool(event.modifierFlags&NSEventModifierFlagControl),bool(event.modifierFlags&NSEventModifierFlagOption),bool(event.modifierFlags&NSEventModifierFlagCommand),false});if(!handled)[super keyUp:event];}

- (void)windowWillClose:(NSNotification*)notification{(void)notification;auto* s=static_cast<MacState*>(self.state);if(s){s->editor.visibility(false);s->open=false;}}
@end

namespace cell::ui {
struct Window::Impl : MacState {
    __strong CellNativeEditorView01* view=nil;
    __strong NSWindow* window=nil;
    explicit Impl(Editor& e):MacState(e){
        editor.invalidate=[this]{dirty=true;if(view)[view setNeedsDisplay:YES];};
        editor.invalidateArea=[this](Rect area){region.add(detail::devicePixels(area,pixelScale(),surface.width(),surface.height()));if(view)[view setNeedsDisplay:YES];};
    }
    ~Impl(){editor.invalidate={};editor.invalidateArea={};close();}
    void close(){editor.nativeWindowHandle=0;editor.visibility(false);
        if(view){NSAccessibilityPostNotification(view,NSAccessibilityUIElementDestroyedNotification);[view.cellTimer invalidate];view.cellTimer=nil;view.state=nullptr;[view removeFromSuperview];view=nil;}
        metal.reset();accessibility.reset();accessibilityConnected=false;elements=nil;children=nil;
        if(window){window.delegate=nil;[window close];window=nil;}open=false;}
};
Window::Window(Editor& e):impl_(std::make_unique<Impl>(e)){}
Window::~Window()=default;
bool Window::open(std::uintptr_t parent,int width,int height){
    auto& p=*impl_;if(p.open||width<1||height<1||width>4096||height>4096)return false;
    p.standalone=parent==0;
    if(p.standalone){[NSApplication sharedApplication];[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];[NSApp finishLaunching];}
    p.view=[[CellNativeEditorView01 alloc]initWithFrame:NSMakeRect(0,0,width,height)];p.view.state=&p;
    // Layer-backed so a Metal sublayer can present; the CoreGraphics path
    // draws into the same layer through drawRect.
    p.view.wantsLayer=YES;p.view.layerContentsRedrawPolicy=NSViewLayerContentsRedrawOnSetNeedsDisplay;
    if(parent){NSView* parentView=(__bridge NSView*)reinterpret_cast<void*>(parent);[parentView addSubview:p.view];}
    else{p.window=[[NSWindow alloc]initWithContentRect:NSMakeRect(0,0,width,height)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];p.window.releasedWhenClosed=NO;p.window.title=[NSString stringWithUTF8String:p.editor.title()];p.window.contentView=p.view;p.window.delegate=p.view;[p.window center];}
    p.stats=WindowPresentationStats{};p.region.setBounds(0,0);
    const double backing=p.view.window.backingScaleFactor>0?p.view.window.backingScaleFactor:(NSScreen.mainScreen.backingScaleFactor>0?NSScreen.mainScreen.backingScaleFactor:1);
    const auto mode=detail::resolvePresentation(p.requestedPresentation);
#if defined(CELL_MACOS_ZIG_UI)
    if(mode==WindowPresentation::gpu)
        p.useSoftware("This local macOS build uses CoreGraphics presentation");
    else
        p.useSoftware({});
#else
    if(mode!=WindowPresentation::software){
        std::string failure;p.metal=detail::createMetalPresenter((__bridge void*)p.view.layer,int(width*backing),int(height*backing),failure);
        if(p.metal){p.stats.backend=p.metal->name();p.stats.gpu=true;p.metal->layout(width,height,backing);}
        else p.useSoftware((mode==WindowPresentation::gpu?"GPU presentation was requested but ":"GPU presentation unavailable: ")+failure);
    } else p.useSoftware({});
#endif
    p.editor.nativeWindowHandle=reinterpret_cast<std::uintptr_t>((__bridge void*)p.view);p.open=true;p.dirty=true;
    p.systemSettings.forget();p.systemSettings.refresh(p.editor);return true;
}
void Window::close(){impl_->close();}
void Window::setPosition(int x,int y){auto&p=*impl_;if(p.window){const auto frame=p.window.frame;const auto screen=p.window.screen?:NSScreen.mainScreen;[p.window setFrameOrigin:NSMakePoint(x,NSMaxY(screen.frame)-y-frame.size.height)];}else if(p.view)[p.view setFrameOrigin:NSMakePoint(x,y)];}
void Window::setSizeLimits(int a,int b,int c,int d){auto&p=*impl_;if(p.window){p.window.contentMinSize=NSMakeSize(std::max(1,a),std::max(1,b));p.window.contentMaxSize=NSMakeSize(std::max(a,c),std::max(b,d));}}
void Window::show(bool visible){auto& p=*impl_;if(!p.open)return;p.view.hidden=!visible;
    p.editor.visibility(visible);
    if(p.window){if(visible){[p.window makeKeyAndOrderFront:nil];[NSApp activateIgnoringOtherApps:YES];}else[p.window orderOut:nil];}
    [p.view.cellTimer invalidate];p.view.cellTimer=nil;
    if(visible){[p.view cellStartTimer];[p.view setNeedsDisplay:YES];}}
bool Window::resize(int width,int height){auto& p=*impl_;if(!p.open||width<1||height<1||width>4096||height>4096)return false;
    if(p.window)[p.window setContentSize:NSMakeSize(width,height)];else[p.view setFrameSize:NSMakeSize(width,height)];p.dirty=true;return true;}
void Window::poll(){auto& p=*impl_;if(!p.open)return;
    if(p.standalone){NSEvent* event;while((event=[NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES]))[NSApp sendEvent:event];[NSApp updateWindows];}
    if(p.view){if(p.editor.advanceFrame())p.dirty=true;if(p.dirty||!p.region.empty()||p.editor.layersPending())[p.view setNeedsDisplay:YES];[p.view cellAccessibilityUpdate];}}
bool Window::isOpen()const{return impl_->open;}
std::uintptr_t Window::nativeHandle()const{return reinterpret_cast<std::uintptr_t>((__bridge void*)impl_->view);}
bool Window::setContentScaleFactor(double factor){
    auto& p=*impl_;if(!validContentScale(factor))return false;if(factor==p.contentScale)return true;
    p.editor.cancelInput();p.contentScale=factor;p.dirty=true;if(p.view)[p.view setNeedsDisplay:YES];return true;
}
double Window::contentScaleFactor()const noexcept{return impl_->contentScale;}
void Window::setPresentation(WindowPresentation mode){impl_->requestedPresentation=mode;}
SystemAccessibility systemAccessibility(){
    SystemAccessibility settings;
    if(detail::systemAccessibilityOverride(settings))return settings;
    NSWorkspace* workspace=NSWorkspace.sharedWorkspace;
    settings.highContrast=workspace.accessibilityDisplayShouldIncreaseContrast;
    settings.reduceMotion=workspace.accessibilityDisplayShouldReduceMotion;
    settings.reduceTransparency=workspace.accessibilityDisplayShouldReduceTransparency;
    NSAppearance* appearance=NSApp?NSApp.effectiveAppearance:NSAppearance.currentDrawingAppearance;
    settings.darkMode=[[appearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua,NSAppearanceNameDarkAqua]] isEqualToString:NSAppearanceNameDarkAqua];
    return settings;  // macOS has no system-wide text size for custom views
}
WindowPresentationStats Window::presentationStats()const{return impl_->stats;}
void Window::setFrameRateLimit(double rate){auto& p=*impl_;p.pacing.limit=std::isfinite(rate)&&rate>=0?rate:60;p.pacing.record(p.stats);if(p.view.cellTimer)[p.view cellStartTimer];}
int Window::frameInterval()const{return impl_->pacing.intervalMilliseconds();}
Point Window::toNativePoint(Point point)const{return nativePoint(point,impl_->contentScale);}
}
