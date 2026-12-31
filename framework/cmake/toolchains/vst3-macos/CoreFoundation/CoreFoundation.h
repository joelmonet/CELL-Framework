// Original Cell declarations for the public Core Foundation ABI used by the
// headless VST3 SDK. These are private to the Zig target, on 64-bit macOS.
#pragma once

#include <cstdarg>
#include <cstdint>
#include <string.h>

using Boolean = unsigned char;
using UInt8 = std::uint8_t;
using UniChar = std::uint16_t;
using CFIndex = long;
using CFOptionFlags = unsigned long;
using CFStringEncoding = std::uint32_t;
using CFTypeRef = const void*;
using CFAllocatorRef = const struct __CFAllocator*;
using CFBundleRef = struct __CFBundle*;
using CFDictionaryRef = const struct __CFDictionary*;
using CFStringRef = const struct __CFString*;
using CFMutableStringRef = struct __CFString*;
using CFURLRef = const struct __CFURL*;
using CFUUIDRef = const struct __CFUUID*;

struct CFRange {
    CFIndex location;
    CFIndex length;
};
struct CFUUIDBytes {
    UInt8 bytes[16];
};
static_assert(sizeof(CFIndex) == 8 && sizeof(CFUUIDBytes) == 16);

constexpr CFRange CFRangeMake(CFIndex location, CFIndex length) {
    return {location, length};
}

enum CFComparisonResult : CFIndex {
    kCFCompareLessThan = -1,
    kCFCompareEqualTo = 0,
    kCFCompareGreaterThan = 1,
};

enum CFStringNormalizationForm : CFIndex {
    kCFStringNormalizationFormD = 0,
    kCFStringNormalizationFormKD = 1,
    kCFStringNormalizationFormC = 2,
    kCFStringNormalizationFormKC = 3,
};

inline constexpr CFOptionFlags kCFCompareCaseInsensitive = 1;
inline constexpr CFStringEncoding kCFStringEncodingMacRoman = 0;
inline constexpr CFStringEncoding kCFStringEncodingMacCentralEurRoman = 29;
inline constexpr CFStringEncoding kCFStringEncodingWindowsLatin1 = 0x0500;
inline constexpr CFStringEncoding kCFStringEncodingASCII = 0x0600;
inline constexpr CFStringEncoding kCFStringEncodingShiftJIS_X0213_00 = 0x0628;
inline constexpr CFStringEncoding kCFStringEncodingUnicode = 0x0100;
inline constexpr CFStringEncoding kCFStringEncodingUTF16 = kCFStringEncodingUnicode;
inline constexpr CFStringEncoding kCFStringEncodingUTF8 = 0x08000100;

#define CFSTR(literal) reinterpret_cast<CFStringRef>(__builtin___CFStringMakeConstantString(literal))

extern "C" {
extern const CFAllocatorRef kCFAllocatorDefault;
extern const CFAllocatorRef kCFAllocatorNull;
CFTypeRef CFRetain(CFTypeRef);
void CFRelease(CFTypeRef);
CFURLRef CFBundleCopyBundleURL(CFBundleRef);
Boolean CFURLGetFileSystemRepresentation(CFURLRef, Boolean, UInt8*, CFIndex);
CFUUIDRef CFUUIDCreate(CFAllocatorRef);
CFUUIDBytes CFUUIDGetUUIDBytes(CFUUIDRef);
CFStringRef CFStringCreateWithBytes(CFAllocatorRef, const UInt8*, CFIndex, CFStringEncoding, Boolean);
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char*, CFStringEncoding);
CFStringRef CFStringCreateWithCharactersNoCopy(CFAllocatorRef, const UniChar*, CFIndex, CFAllocatorRef);
CFStringRef CFStringCreateWithFormat(CFAllocatorRef, CFDictionaryRef, CFStringRef, ...);
CFStringRef CFStringCreateWithFormatAndArguments(CFAllocatorRef, CFDictionaryRef, CFStringRef, std::va_list);
CFMutableStringRef CFStringCreateMutable(CFAllocatorRef, CFIndex);
CFMutableStringRef CFStringCreateMutableWithExternalCharactersNoCopy(CFAllocatorRef, UniChar*, CFIndex, CFIndex, CFAllocatorRef);
void CFStringAppendCString(CFMutableStringRef, const char*, CFStringEncoding);
void CFStringAppendCharacters(CFMutableStringRef, const UniChar*, CFIndex);
CFComparisonResult CFStringCompare(CFStringRef, CFStringRef, CFOptionFlags);
CFComparisonResult CFStringCompareWithOptions(CFStringRef, CFStringRef, CFRange, CFOptionFlags);
CFIndex CFStringFindAndReplace(CFMutableStringRef, CFStringRef, CFStringRef, CFRange, CFOptionFlags);
CFIndex CFStringGetBytes(CFStringRef, CFRange, CFStringEncoding, UInt8, Boolean, UInt8*, CFIndex, CFIndex*);
Boolean CFStringGetCString(CFStringRef, char*, CFIndex, CFStringEncoding);
double CFStringGetDoubleValue(CFStringRef);
std::int32_t CFStringGetIntValue(CFStringRef);
CFIndex CFStringGetLength(CFStringRef);
CFIndex CFStringGetMaximumSizeForEncoding(CFIndex, CFStringEncoding);
void CFStringLowercase(CFMutableStringRef, const struct __CFLocale*);
void CFStringNormalize(CFMutableStringRef, CFStringNormalizationForm);
void CFStringUppercase(CFMutableStringRef, const struct __CFLocale*);
}

extern "C" {
CFURLRef CFURLCreateFromFileSystemRepresentation(CFAllocatorRef,const UInt8*,CFIndex,Boolean);
CFBundleRef CFBundleCreate(CFAllocatorRef,CFURLRef);
Boolean CFBundleLoadExecutable(CFBundleRef);
void CFBundleUnloadExecutable(CFBundleRef);
void* CFBundleGetFunctionPointerForName(CFBundleRef,CFStringRef);
CFIndex CFGetRetainCount(CFTypeRef);
}

// Run-loop ABI for the VST3 SDK's macOS control timer.
using CFRunLoopRef = struct __CFRunLoop*;
using CFRunLoopTimerRef = struct __CFRunLoopTimer*;
using CFRunLoopMode = CFStringRef;
using CFRunLoopTimerCallBack = void (*)(CFRunLoopTimerRef, void*);
struct CFRunLoopTimerContext {
    CFIndex version;
    void* info;
    const void* (*retain)(const void*);
    void (*release)(const void*);
    CFStringRef (*copyDescription)(const void*);
};
static_assert(sizeof(CFRunLoopTimerContext) == 40);
extern "C" {
extern const CFRunLoopMode kCFRunLoopCommonModes;
double CFAbsoluteTimeGetCurrent();
CFRunLoopRef CFRunLoopGetMain();
CFRunLoopTimerRef CFRunLoopTimerCreate(CFAllocatorRef, double, double, CFOptionFlags,
                                     CFIndex, CFRunLoopTimerCallBack, CFRunLoopTimerContext*);
void CFRunLoopAddTimer(CFRunLoopRef, CFRunLoopTimerRef, CFRunLoopMode);
void CFRunLoopRemoveTimer(CFRunLoopRef, CFRunLoopTimerRef, CFRunLoopMode);
}
