// Offline declaration-only supplements for host.mm. No Apple SDK implementation.
#pragma once
#include "native_entry_contract.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define PRIu32 __UINT32_FMTu__
#define PRIu64 __UINT64_FMTu__
#define PRIx32 __UINT32_FMTx__
#define CLOCK_MONOTONIC 6
#define OS_LOG_DEFAULT nullptr

struct timespec {
    long tv_sec;
    long tv_nsec;
};

extern "C" {
extern void* stdout;
int clock_gettime(int, timespec*);
int fflush(void*);
int printf(const char*, ...) __attribute__((format(printf, 1, 2)));
int snprintf(char*, size_t, const char*, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char*, size_t, const char*, va_list) __attribute__((format(printf, 3, 0)));
void os_log(void*, const char*, ...) __attribute__((format(os_log, 2, 3)));
void* realloc(void*, size_t);
void free(void*);
void* memcpy(void*, const void*, size_t);
uint32_t _dyld_image_count(void);
const char* _dyld_get_image_name(uint32_t);
CGSize CGSizeMake(CGFloat, CGFloat);
}

@interface NSBundle (NovaHostPaths)
@property(readonly) NSString* bundlePath;
@property(readonly) NSString* executablePath;
@end

@interface NSString (NovaHostText)
@property(readonly) const char* UTF8String;
@end

typedef long NSInteger;
typedef struct {
    NSInteger majorVersion;
    NSInteger minorVersion;
    NSInteger patchVersion;
} NSOperatingSystemVersion;

@interface NSProcessInfo : NSObject
+ (instancetype)processInfo;
@property(readonly) NSOperatingSystemVersion operatingSystemVersion;
@end

typedef enum : NSUInteger {
    MTLGPUFamilyApple3 = 1003,
    MTLGPUFamilyApple4,
    MTLGPUFamilyApple5,
    MTLGPUFamilyApple6,
    MTLGPUFamilyApple7,
    MTLGPUFamilyApple8,
    MTLGPUFamilyApple9 __attribute__((availability(ios, introduced = 17.0))),
} MTLGPUFamily;

@protocol MTLDevice <NSObject>
@property(readonly) NSString* name;
- (BOOL)supportsFamily:(MTLGPUFamily)family;
@end

enum { MTLPixelFormatBGRA8Unorm = 80 };
@interface CAMetalLayer (NovaDrawable)
@property NSUInteger pixelFormat;
@property CGSize drawableSize;
@property(strong) id<MTLDevice> device;
@end
