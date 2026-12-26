// How fast a layer hands out images with vertical sync off, in each way a client can ask for them.
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <atomic>
#include <chrono>
#include <cstdio>
using Clock = std::chrono::steady_clock;
static double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
static void events() {
    while (NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) [NSApp sendEvent:e];
}
int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        NSScreen* screen = NSScreen.mainScreen;
        std::printf("screen %.0fx%.0f, %ld Hz at most\n", screen.frame.size.width, screen.frame.size.height, (long)screen.maximumFramesPerSecond);
        auto window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 1280, 720) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [gpu newCommandQueue];
        auto layer = [CAMetalLayer layer];
        layer.device = gpu; layer.pixelFormat = MTLPixelFormatBGRA8Unorm; layer.drawableSize = CGSizeMake(1280, 720);
        window.contentView.wantsLayer = YES; window.contentView.layer = layer;
        [window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
        events();
        auto spare = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1280 height:720 mipmapped:NO];
        spare.usage = MTLTextureUsageRenderTarget; spare.storageMode = MTLStorageModePrivate;
        id<MTLTexture> own = [gpu newTextureWithDescriptor:spare];
        dispatch_queue_t fetch = dispatch_queue_create("fetch", DISPATCH_QUEUE_SERIAL);
        for (const bool whole : {false, true}) {
            if (whole) { [window setStyleMask:NSWindowStyleMaskBorderless]; [window setFrame:screen.frame display:YES]; [window setLevel:NSScreenSaverWindowLevel]; events(); }
            for (const bool sync : {true, false}) for (const bool only : {true, false}) for (const int count : {2, 3}) for (const bool apart : {false, true}) {
                if (apart && (sync || count == 2)) continue;
                layer.displaySyncEnabled = sync; layer.framebufferOnly = only; layer.maximumDrawableCount = count;
                __block id<CAMetalDrawable> ready = nil; __block bool asked = false; NSObject* lock = [NSObject new];
                dispatch_semaphore_t flight = dispatch_semaphore_create(2);
                int frames = 0, shown = 0; double waited = 0;
                const auto from = Clock::now();
                while (Clock::now() - from < std::chrono::milliseconds(1500)) {
                    @autoreleasepool {
                        events();
                        dispatch_semaphore_wait(flight, DISPATCH_TIME_FOREVER);
                        const auto before = Clock::now();
                        id<CAMetalDrawable> image = nil;
                        if (apart) {
                            @synchronized(lock) {
                                image = ready; ready = nil;
                                if (!image && !asked) { asked = true; dispatch_async(fetch, ^{ id<CAMetalDrawable> d = [layer nextDrawable]; @synchronized(lock) { ready = d; asked = false; } }); }
                            }
                        } else image = [layer nextDrawable];
                        waited += ms(Clock::now() - before);
                        auto pass = [MTLRenderPassDescriptor new];
                        pass.colorAttachments[0].texture = image ? image.texture : own;
                        pass.colorAttachments[0].loadAction = MTLLoadActionClear; pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                        pass.colorAttachments[0].clearColor = MTLClearColorMake(frames % 2, 0.5, 0, 1);
                        id<MTLCommandBuffer> commands = [queue commandBuffer];
                        [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
                        if (image) { [commands presentDrawable:image]; ++shown; }
                        [commands addCompletedHandler:^(id<MTLCommandBuffer>) { dispatch_semaphore_signal(flight); }];
                        [commands commit];
                        ++frames;
                    }
                }
                const double s = ms(Clock::now() - from) / 1000;
                for (int i = 0; i < 2; ++i) dispatch_semaphore_wait(flight, DISPATCH_TIME_FOREVER);
                for (int i = 0; i < 2; ++i) dispatch_semaphore_signal(flight);
                dispatch_sync(fetch, ^{});
                std::printf("%s sync %d, only drawn %d, %d images, %s: %.1f frames/s, %.1f shown/s, %.2f ms waited a frame\n", whole ? "whole screen" : "window", sync, only, count,
                            apart ? "fetched apart" : "fetched in line", frames / s, shown / s, waited / frames);
                std::fflush(stdout);
            }
        }
    }
}
