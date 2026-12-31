// SPDX-License-Identifier: Apache-2.0
// Private declarations for the AppKit, Foundation and CoreGraphics interfaces
// used by Cell's macOS software editor. The system frameworks implement them.
#pragma once

#if !defined(__APPLE__) || !defined(__OBJC__)
#error CellAppKit.hpp is for Darwin Objective-C++ compilation
#endif

#include <cstddef>
#include <cstdint>

#if __OBJC_BOOL_IS_BOOL
using BOOL = bool;
#else
using BOOL = signed char;
#endif

#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define nil ((id)0)

using NSInteger = long;
using NSUInteger = unsigned long;
using CGFloat = double;
struct CGPoint { CGFloat x, y; };
struct CGSize { CGFloat width, height; };
struct CGRect { CGPoint origin; CGSize size; };
using NSPoint = CGPoint;
using NSSize = CGSize;
using NSRect = CGRect;
constexpr NSRect NSZeroRect{};
constexpr NSPoint NSMakePoint(CGFloat x, CGFloat y) { return {x, y}; }
constexpr NSSize NSMakeSize(CGFloat width, CGFloat height) { return {width, height}; }
constexpr CGRect CGRectMake(CGFloat x, CGFloat y, CGFloat width, CGFloat height) {
    return {{x, y}, {width, height}};
}
constexpr NSRect NSMakeRect(CGFloat x, CGFloat y, CGFloat width, CGFloat height) {
    return CGRectMake(x, y, width, height);
}
constexpr CGFloat NSMaxY(NSRect rect) { return rect.origin.y + rect.size.height; }

using NSWindowStyleMask = NSUInteger;
constexpr NSWindowStyleMask NSWindowStyleMaskTitled = 1 << 0;
constexpr NSWindowStyleMask NSWindowStyleMaskClosable = 1 << 1;
constexpr NSWindowStyleMask NSWindowStyleMaskResizable = 1 << 3;
using NSBackingStoreType = NSUInteger;
constexpr NSBackingStoreType NSBackingStoreBuffered = 2;
using NSApplicationActivationPolicy = NSInteger;
constexpr NSApplicationActivationPolicy NSApplicationActivationPolicyRegular = 0;
using NSViewLayerContentsRedrawPolicy = NSInteger;
constexpr NSViewLayerContentsRedrawPolicy NSViewLayerContentsRedrawOnSetNeedsDisplay = 1;
using NSModalResponse = NSInteger;
constexpr NSModalResponse NSModalResponseOK = 1;
using NSEventMask = unsigned long long;
constexpr NSEventMask NSEventMaskAny = ~NSEventMask{};
using NSEventModifierFlags = NSUInteger;
constexpr NSEventModifierFlags NSEventModifierFlagShift = 1 << 17;
constexpr NSEventModifierFlags NSEventModifierFlagControl = 1 << 18;
constexpr NSEventModifierFlags NSEventModifierFlagOption = 1 << 19;
constexpr NSEventModifierFlags NSEventModifierFlagCommand = 1 << 20;
constexpr NSInteger NSAccessibilityPriorityMedium = 50;
constexpr NSInteger NSAccessibilityPriorityHigh = 90;

using CGContextRef = struct CGContext*;
using CGColorSpaceRef = struct CGColorSpace*;
using CGDataProviderRef = struct CGDataProvider*;
using CGImageRef = struct CGImage*;
using CGBitmapInfo = std::uint32_t;
constexpr CGBitmapInfo kCGImageAlphaPremultipliedFirst = 2;
constexpr CGBitmapInfo kCGBitmapByteOrder32Little = 2 << 12;
enum CGColorRenderingIntent : std::int32_t { kCGRenderingIntentDefault = 0 };
extern "C" {
CGColorSpaceRef CGColorSpaceCreateDeviceRGB();
void CGColorSpaceRelease(CGColorSpaceRef);
CGDataProviderRef CGDataProviderCreateWithData(void*, const void*, std::size_t,
    void (*)(void*, const void*, std::size_t));
void CGDataProviderRelease(CGDataProviderRef);
CGImageRef CGImageCreate(std::size_t, std::size_t, std::size_t, std::size_t, std::size_t,
    CGColorSpaceRef, CGBitmapInfo, CGDataProviderRef, const CGFloat*, bool, CGColorRenderingIntent);
void CGImageRelease(CGImageRef);
void CGContextSaveGState(CGContextRef);
void CGContextRestoreGState(CGContextRef);
void CGContextTranslateCTM(CGContextRef, CGFloat, CGFloat);
void CGContextScaleCTM(CGContextRef, CGFloat, CGFloat);
void CGContextDrawImage(CGContextRef, CGRect, CGImageRef);

struct dispatch_queue_s;
extern dispatch_queue_s _dispatch_main_q;
void dispatch_async(dispatch_queue_s*, void (^)());
}
inline dispatch_queue_s* dispatch_get_main_queue() { return &_dispatch_main_q; }

@class NSString, NSArray, NSDictionary, NSDate, NSEvent, NSWindow, NSView, CALayer,
    NSAppearance, NSNotification, NSScreen, NSURL;
using NSAccessibilityRole = NSString*;

__attribute__((objc_root_class))
@interface NSObject
+ (instancetype)alloc;
+ (Class)class;
- (instancetype)init;
- (BOOL)respondsToSelector:(SEL)selector;
- (BOOL)isKindOfClass:(Class)other;
@end

@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char*)value;
@property(readonly) NSUInteger length;
@property(readonly) const char* UTF8String;
- (unsigned short)characterAtIndex:(NSUInteger)index;
- (BOOL)isEqualToString:(NSString*)value;
@end

@interface NSNumber : NSObject
+ (NSNumber*)numberWithInt:(int)value;
+ (NSNumber*)numberWithInteger:(NSInteger)value;
+ (NSNumber*)numberWithLong:(long)value;
+ (NSNumber*)numberWithLongLong:(long long)value;
+ (NSNumber*)numberWithUnsignedLong:(unsigned long)value;
+ (NSNumber*)numberWithUnsignedLongLong:(unsigned long long)value;
+ (NSNumber*)numberWithDouble:(double)value;
- (double)doubleValue;
@end

@interface NSArray<__covariant ObjectType> : NSObject
+ (instancetype)array;
+ (instancetype)arrayWithObjects:(const id[])objects count:(NSUInteger)count;
@property(readonly) NSUInteger count;
@end

@interface NSMutableArray<ObjectType> : NSArray<ObjectType>
+ (instancetype)array;
+ (instancetype)arrayWithCapacity:(NSUInteger)capacity;
- (void)addObject:(ObjectType)object;
@end

@interface NSDictionary<__covariant KeyType, __covariant ObjectType> : NSObject
+ (instancetype)dictionaryWithObjects:(const id[])objects forKeys:(const id[])keys count:(NSUInteger)count;
- (ObjectType)objectForKeyedSubscript:(KeyType)key;
@end

@interface NSMutableDictionary<KeyType, ObjectType> : NSDictionary<KeyType, ObjectType>
+ (instancetype)dictionary;
+ (instancetype)dictionaryWithCapacity:(NSUInteger)capacity;
- (void)setObject:(ObjectType)object forKeyedSubscript:(KeyType)key;
@end

@interface NSDate : NSObject
+ (instancetype)distantPast;
@end

@interface NSURL : NSObject
+ (instancetype)fileURLWithFileSystemRepresentation:(const char*)path
                                        isDirectory:(BOOL)isDirectory relativeToURL:(NSURL*)base;
@property(readonly) const char* fileSystemRepresentation;
@end

@interface NSTimer : NSObject
+ (NSTimer*)timerWithTimeInterval:(double)interval target:(id)target selector:(SEL)selector
                        userInfo:(id)info repeats:(BOOL)repeats;
@property double tolerance;
- (void)invalidate;
@end

@interface NSRunLoop : NSObject
+ (NSRunLoop*)mainRunLoop;
- (void)addTimer:(NSTimer*)timer forMode:(NSString*)mode;
@end

@interface NSResponder : NSObject
- (BOOL)resignFirstResponder;
- (void)keyDown:(NSEvent*)event;
- (void)keyUp:(NSEvent*)event;
@end

@protocol NSWindowDelegate
@end

@interface NSView : NSResponder
- (instancetype)initWithFrame:(NSRect)rect;
@property(readonly) NSWindow* window;
@property(readonly) NSRect bounds;
@property(readonly) CALayer* layer;
@property(getter=isHidden) BOOL hidden;
@property BOOL wantsLayer;
@property NSViewLayerContentsRedrawPolicy layerContentsRedrawPolicy;
- (void)addSubview:(NSView*)view;
- (void)removeFromSuperview;
- (NSPoint)convertPoint:(NSPoint)point fromView:(NSView*)view;
- (void)setNeedsDisplay:(BOOL)needed;
- (void)setFrameOrigin:(NSPoint)origin;
- (void)setFrameSize:(NSSize)size;
@end

@interface NSWindow : NSResponder
- (instancetype)initWithContentRect:(NSRect)rect styleMask:(NSWindowStyleMask)mask
                            backing:(NSBackingStoreType)backing defer:(BOOL)defer;
@property(readonly) const NSRect frame;
@property(readonly, getter=isVisible) BOOL visible;
@property(readonly) CGFloat backingScaleFactor;
@property(readonly) NSScreen* screen;
@property(readonly) NSResponder* firstResponder;
@property(weak) id<NSWindowDelegate> delegate;
@property(strong) NSView* contentView;
@property(copy) NSString* title;
@property(getter=isReleasedWhenClosed) BOOL releasedWhenClosed;
@property NSSize contentMinSize;
@property NSSize contentMaxSize;
- (void)center;
- (void)close;
- (void)setContentSize:(NSSize)size;
- (void)setFrameOrigin:(NSPoint)origin;
- (NSPoint)convertPointFromScreen:(NSPoint)point;
- (BOOL)makeFirstResponder:(NSResponder*)responder;
- (void)makeKeyAndOrderFront:(id)sender;
- (void)orderOut:(id)sender;
@end

@interface NSApplication : NSResponder
+ (NSApplication*)sharedApplication;
@property(readonly) NSAppearance* effectiveAppearance;
- (BOOL)setActivationPolicy:(NSApplicationActivationPolicy)policy;
- (void)finishLaunching;
- (void)activateIgnoringOtherApps:(BOOL)ignore;
- (NSEvent*)nextEventMatchingMask:(NSEventMask)mask untilDate:(NSDate*)date
                          inMode:(NSString*)mode dequeue:(BOOL)dequeue;
- (void)sendEvent:(NSEvent*)event;
- (void)updateWindows;
@end

@interface NSScreen : NSObject
+ (NSScreen*)mainScreen;
@property(readonly) NSRect frame;
@property(readonly) CGFloat backingScaleFactor;
@property(readonly) NSInteger maximumFramesPerSecond;
@end

@interface NSEvent : NSObject
@property(readonly) NSPoint locationInWindow;
@property(readonly) CGFloat scrollingDeltaY;
@property(readonly) NSInteger clickCount;
@property(readonly) NSEventModifierFlags modifierFlags;
@property(readonly) unsigned short keyCode;
@property(readonly) NSString* charactersIgnoringModifiers;
@property(readonly) BOOL isARepeat;
@end

@interface NSGraphicsContext : NSObject
+ (NSGraphicsContext*)currentContext;
@property(readonly) CGContextRef CGContext;
@end

@interface NSAccessibilityElement : NSObject
- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector;
@end

@interface NSWorkspace : NSObject
+ (NSWorkspace*)sharedWorkspace;
@property(readonly) BOOL accessibilityDisplayShouldIncreaseContrast;
@property(readonly) BOOL accessibilityDisplayShouldReduceMotion;
@property(readonly) BOOL accessibilityDisplayShouldReduceTransparency;
@end

@interface NSAppearance : NSObject
+ (NSAppearance*)currentDrawingAppearance;
- (NSString*)bestMatchFromAppearancesWithNames:(NSArray<NSString*>*)names;
@end

@interface NSSavePanel : NSWindow
+ (NSSavePanel*)savePanel;
@property BOOL canCreateDirectories;
@property BOOL allowsOtherFileTypes;
@property(copy) NSArray<NSString*>* allowedFileTypes;
@property(strong) NSURL* directoryURL;
@property(copy) NSString* nameFieldStringValue;
@property(readonly) NSURL* URL;
- (void)beginSheetModalForWindow:(NSWindow*)parent completionHandler:(void (^)(NSModalResponse))handler;
- (void)beginWithCompletionHandler:(void (^)(NSModalResponse))handler;
- (void)cancel:(id)sender;
@end

@interface NSOpenPanel : NSSavePanel
+ (NSOpenPanel*)openPanel;
@property BOOL canChooseDirectories;
@property BOOL canChooseFiles;
@property BOOL allowsMultipleSelection;
@end

extern "C" {
extern NSApplication* NSApp;
extern NSString* const NSDefaultRunLoopMode;
extern NSString* const NSRunLoopCommonModes;
extern NSString* const NSAppearanceNameAqua;
extern NSString* const NSAppearanceNameDarkAqua;
extern NSString* const NSAccessibilityAnnouncementKey;
extern NSString* const NSAccessibilityPriorityKey;
extern NSString* const NSAccessibilityAnnouncementRequestedNotification;
extern NSString* const NSAccessibilityLayoutChangedNotification;
extern NSString* const NSAccessibilityTitleChangedNotification;
extern NSString* const NSAccessibilityFocusedUIElementChangedNotification;
extern NSString* const NSAccessibilityValueChangedNotification;
extern NSString* const NSAccessibilityMovedNotification;
extern NSString* const NSAccessibilityUIElementDestroyedNotification;
extern NSAccessibilityRole const NSAccessibilityUnknownRole;
extern NSAccessibilityRole const NSAccessibilitySliderRole;
extern NSAccessibilityRole const NSAccessibilityTextFieldRole;
extern NSAccessibilityRole const NSAccessibilityCheckBoxRole;
extern NSAccessibilityRole const NSAccessibilityButtonRole;
extern NSAccessibilityRole const NSAccessibilityRadioButtonRole;
extern NSAccessibilityRole const NSAccessibilityGroupRole;
NSRect NSAccessibilityFrameInView(NSView* view, NSRect rect);
void NSAccessibilityPostNotification(id element, NSString* notification);
void NSAccessibilityPostNotificationWithUserInfo(id element, NSString* notification, NSDictionary* info);
}

// Band Aide uses the SDK's retained callback containment, screen geometry,
// and file drag interfaces in addition to the reference editor's ABI subset.
constexpr NSPoint NSZeroPoint{};
constexpr NSRect NSInsetRect(NSRect r,CGFloat dx,CGFloat dy){return {{r.origin.x+dx,r.origin.y+dy},{r.size.width-2*dx,r.size.height-2*dy}};}
using NSAutoresizingMaskOptions=NSUInteger;
constexpr NSAutoresizingMaskOptions NSViewWidthSizable=2,NSViewHeightSizable=16;
constexpr unsigned short NSF1FunctionKey=0xf704,NSF12FunctionKey=0xf70f;
using NSEventType=NSUInteger;
constexpr NSEventType NSEventTypeLeftMouseDown=1,NSEventTypeLeftMouseUp=2,NSEventTypeLeftMouseDragged=6;
using NSDragOperation=NSUInteger;
using NSDraggingContext=NSInteger;
constexpr NSDragOperation NSDragOperationCopy=1;
constexpr NSUInteger NSUTF8StringEncoding=4;
@class NSDraggingSession,NSDraggingItem,NSImage,NSColor,NSNotification;
@protocol NSDraggingSource
- (NSDragOperation)draggingSession:(NSDraggingSession*)session sourceOperationMaskForDraggingContext:(NSDraggingContext)context;
@end
@interface NSException:NSObject @end
@interface NSColor:NSObject
+ (NSColor*)blackColor;
+ (NSColor*)whiteColor;
- (void)setFill;
@end
@interface NSDraggingSession:NSObject @end
@interface NSImage:NSObject @end
@interface NSDraggingItem:NSObject
- (instancetype)initWithPasteboardWriter:(id)writer;
- (void)setDraggingFrame:(NSRect)frame contents:(id)contents;
@end
@interface NSFileManager:NSObject
+ (NSFileManager*)defaultManager;
- (BOOL)fileExistsAtPath:(NSString*)path;
@end
@interface NSString(CellCrossDrawing)
- (instancetype)initWithBytes:(const void*)bytes length:(NSUInteger)length encoding:(NSUInteger)encoding;
- (void)drawInRect:(NSRect)rect withAttributes:(NSDictionary*)attributes;
@end
@interface NSArray(CellCrossGeometry)
@property(readonly) id firstObject;
@end
@interface NSURL(CellCrossDrag)
+ (NSURL*)fileURLWithPath:(NSString*)path;
@end
@interface NSView(CellCrossGeometry)
@property NSAutoresizingMaskOptions autoresizingMask;
- (NSPoint)convertPoint:(NSPoint)point toView:(NSView*)view;
- (void)viewDidChangeBackingProperties;
- (NSDraggingSession*)beginDraggingSessionWithItems:(NSArray*)items event:(NSEvent*)event source:(id<NSDraggingSource>)source;
@end
@interface NSWindow(CellCrossGeometry)
- (NSPoint)convertPointToScreen:(NSPoint)point;
@end
@interface NSScreen(CellCrossGeometry)
+ (NSArray<NSScreen*>*)screens;
@property(readonly) NSRect visibleFrame;
@end
@interface NSEvent(CellCrossDrag)
@property(readonly) NSEventType type;
@end
@interface NSApplication(CellCrossDrag)
@property(readonly) NSEvent* currentEvent;
@end
@interface NSWorkspace(CellCrossDrag)
- (NSImage*)iconForFile:(NSString*)path;
@end
extern "C" {
void NSRectFill(NSRect rect);
extern NSString*const NSForegroundColorAttributeName;
}
