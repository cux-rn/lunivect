/*
 * Lunivect tests - macOS Metal capability probe (T2-MTL-01 PR 1, ADR-0012).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (MRC) per ADR-0012. Probes what the macOS runner provides before
 * implementing the Metal GPU backend:
 *   1. MTLCreateSystemDefaultDevice() and MTLCopyAllDevices() properties;
 *   2. Offscreen Metal render clear + pixel readback + inline MSL compilation;
 *   3. Minimal pure-Metal texture sampling (KI-039 isolation under MTL_SHADER_VALIDATION=1);
 *   4. NSWindow + CAMetalLayer creation and [CAMetalLayer nextDrawable] + present;
 *   5. RFC-0005 GPU timestamp support (MTLCounterSamplingPointAtStageBoundary,
 *      MTLCommonCounterSetTimestamp, MTLCounterSampleBuffer resolve, GPUStartTime/GPUEndTime).
 * Always exits 0 after printing the diagnostic report so CI logs capture every capability.
 */
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LNV_PROBE_RELEASE(obj) \
    do {                       \
        if ((obj) != nil) {    \
            [(obj) release];   \
            (obj) = nil;       \
        }                      \
    } while (0)

static const char *yes_no(bool v) { return v ? "yes" : "no"; }

static void print_device_info(id<MTLDevice> dev, const char *tag)
{
    if (dev == nil) {
        printf("[%s] device: (null)\n", tag);
        return;
    }
    printf("[%s] name: %s\n", tag, dev.name != nil ? [dev.name UTF8String] : "(null)");
    printf("[%s] registryID=0x%llx lowPower=%s headless=%s removable=%s unifiedMemory=%s maxWorkingSet=%llu MiB\n",
           tag, (unsigned long long)dev.registryID, yes_no(dev.isLowPower), yes_no(dev.isHeadless),
           yes_no(dev.isRemovable), yes_no(dev.hasUnifiedMemory),
           (unsigned long long)(dev.recommendedMaxWorkingSetSize / (1024ull * 1024ull)));
    if (@available(macOS 10.15, *)) {
        bool apple7 = [dev supportsFamily:MTLGPUFamilyApple7];
        bool apple8 = [dev supportsFamily:MTLGPUFamilyApple8];
        bool mac2 = [dev supportsFamily:MTLGPUFamilyMac2];
        bool common3 = [dev supportsFamily:MTLGPUFamilyCommon3];
        printf("[%s] families: Apple7=%s Apple8=%s Mac2=%s Common3=%s\n",
               tag, yes_no(apple7), yes_no(apple8), yes_no(mac2), yes_no(common3));
    }
}

static bool probe_offscreen_and_msl(id<MTLDevice> dev, id<MTLCommandQueue> queue)
{
    bool clear_ok = false;
    bool msl_ok = false;

    @autoreleasepool {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:64
                                                                                     height:64
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        td.storageMode = dev.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;

        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        if (tex == nil) {
            printf("[offscreen] newTextureWithDescriptor failed\n");
        } else {
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = tex;
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.5, 0.75, 1.0);

            id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rpd];
            [enc endEncoding];

            if (!dev.hasUnifiedMemory) {
                id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
                [blit synchronizeResource:tex];
                [blit endEncoding];
            }

            [cmd commit];
            [cmd waitUntilCompleted];

            if (cmd.status == MTLCommandBufferStatusCompleted) {
                unsigned char px[4] = {0, 0, 0, 0};
                [tex getBytes:px bytesPerRow:64 * 4 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
                clear_ok = (px[0] >= 62 && px[0] <= 66 && px[1] >= 126 && px[1] <= 130 &&
                            px[2] >= 189 && px[2] <= 193 && px[3] == 255);
                printf("[offscreen] clear readback pixel=(%u,%u,%u,%u) expected=(64,128,191,255) ok=%s",
                       (unsigned)px[0], (unsigned)px[1], (unsigned)px[2], (unsigned)px[3], yes_no(clear_ok));
                if (@available(macOS 10.15, *)) {
                    printf(" cmd_gpu_s=%.6f", cmd.GPUEndTime - cmd.GPUStartTime);
                }
                printf("\n");
            } else {
                NSError *err = cmd.error;
                printf("[offscreen] command buffer status=%ld error=%s\n", (long)cmd.status,
                       err != nil ? [[err localizedDescription] UTF8String] : "(none)");
            }
            LNV_PROBE_RELEASE(tex);
        }

        NSString *src = @"#include <metal_stdlib>\n"
                         "using namespace metal;\n"
                         "vertex float4 vs_main(uint vid [[vertex_id]]) {\n"
                         "    float2 p = float2((vid == 2) ? 3.0 : -1.0, (vid == 1) ? 3.0 : -1.0);\n"
                         "    return float4(p, 0.0, 1.0);\n"
                         "}\n"
                         "fragment float4 fs_main() { return float4(1.0, 0.0, 0.0, 1.0); }\n";
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
        if (lib != nil) {
            id<MTLFunction> vs = [lib newFunctionWithName:@"vs_main"];
            id<MTLFunction> fs = [lib newFunctionWithName:@"fs_main"];
            msl_ok = (vs != nil && fs != nil);
            printf("[msl] runtime compile ok=%s (vs=%s fs=%s)\n",
                   yes_no(msl_ok), yes_no(vs != nil), yes_no(fs != nil));
            LNV_PROBE_RELEASE(vs);
            LNV_PROBE_RELEASE(fs);
            LNV_PROBE_RELEASE(lib);
        } else {
            printf("[msl] runtime compile failed: %s\n",
                   err != nil ? [[err localizedDescription] UTF8String] : "(unknown)");
        }
    }

    return clear_ok && msl_ok;
}

/* Minimal pure-Metal texture sample (no Lunivect code) to isolate KI-039 under MTL_SHADER_VALIDATION=1. */
static bool probe_texture_sample(id<MTLDevice> dev, id<MTLCommandQueue> queue)
{
    bool sample_ok = false;

    @autoreleasepool {
        static const unsigned char texels[16] = {
            200, 100, 50, 255, 200, 100, 50, 255,
            200, 100, 50, 255, 200, 100, 50, 255,
        };
        NSString *src =
            @"#include <metal_stdlib>\n"
             "using namespace metal;\n"
             "struct VSOut { float4 pos [[position]]; float2 uv; };\n"
             "vertex VSOut vs_tex(uint vid [[vertex_id]]) {\n"
             "    VSOut o;\n"
             "    float2 p = float2((vid == 2) ? 3.0 : -1.0, (vid == 1) ? 3.0 : -1.0);\n"
             "    o.pos = float4(p, 0.0, 1.0);\n"
             "    o.uv = float2(0.5, 0.5);\n"
             "    return o;\n"
             "}\n"
             "fragment float4 fs_tex(VSOut in [[stage_in]], texture2d<float> tex [[texture(0)]],\n"
             "                       sampler smp [[sampler(0)]]) {\n"
             "    return tex.sample(smp, in.uv);\n"
             "}\n";
        NSError *err = nil;
        MTLCompileOptions *opts = [[MTLCompileOptions alloc] init];
        opts.languageVersion = MTLLanguageVersion2_1;
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:opts error:&err];
        [opts release];
        if (lib == nil) {
            printf("[texsample] compile failed: %s\n",
                   err != nil ? [[err localizedDescription] UTF8String] : "(unknown)");
            return false;
        }
        id<MTLFunction> vs = [lib newFunctionWithName:@"vs_tex"];
        id<MTLFunction> fs = [lib newFunctionWithName:@"fs_tex"];

        MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];
        rpd.vertexFunction = vs;
        rpd.fragmentFunction = fs;
        rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
        [rpd release];

        MTLTextureDescriptor *src_td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                          width:2
                                                                                         height:2
                                                                                      mipmapped:NO];
        src_td.usage = MTLTextureUsageShaderRead;
        src_td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> src_tex = [dev newTextureWithDescriptor:src_td];

        MTLTextureDescriptor *rt_td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                         width:16
                                                                                        height:16
                                                                                     mipmapped:NO];
        rt_td.usage = MTLTextureUsageRenderTarget;
        rt_td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> rt_tex = [dev newTextureWithDescriptor:rt_td];

        id<MTLBuffer> staging = [dev newBufferWithBytes:texels length:sizeof(texels) options:MTLResourceStorageModeShared];
        id<MTLBuffer> readback = [dev newBufferWithLength:256u * 16u options:MTLResourceStorageModeShared];

        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = MTLSamplerMinMagFilterNearest;
        sd.magFilter = MTLSamplerMinMagFilterNearest;
        sd.mipFilter = MTLSamplerMipFilterNearest;
        sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
        sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> smp = [dev newSamplerStateWithDescriptor:sd];
        [sd release];

        if (pso != nil && src_tex != nil && rt_tex != nil && staging != nil && readback != nil && smp != nil) {
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
            [blit copyFromBuffer:staging
                    sourceOffset:0
               sourceBytesPerRow:8
             sourceBytesPerImage:0
                      sourceSize:MTLSizeMake(2, 2, 1)
                       toTexture:src_tex
                destinationSlice:0
                destinationLevel:0
               destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];

            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = rt_tex;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 1.0, 1.0);
            id<MTLRenderCommandEncoder> ren = [cmd renderCommandEncoderWithDescriptor:rp];
            [ren setRenderPipelineState:pso];
            [ren setFragmentTexture:src_tex atIndex:0];
            [ren setFragmentSamplerState:smp atIndex:0];
            [ren drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [ren endEncoding];

            blit = [cmd blitCommandEncoder];
            [blit copyFromTexture:rt_tex
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(16, 16, 1)
                         toBuffer:readback
                destinationOffset:0
           destinationBytesPerRow:256
         destinationBytesPerImage:0];
            [blit endEncoding];

            [cmd commit];
            [cmd waitUntilCompleted];

            if (cmd.status == MTLCommandBufferStatusCompleted) {
                const unsigned char *base = (const unsigned char *)[readback contents];
                const unsigned char *px = base + 8u * 256u + 8u * 4u;
                sample_ok = (px[0] == 200 && px[1] == 100 && px[2] == 50 && px[3] == 255);
                printf("[texsample] pixel=(%u,%u,%u,%u) expected=(200,100,50,255) ok=%s\n",
                       (unsigned)px[0], (unsigned)px[1], (unsigned)px[2], (unsigned)px[3], yes_no(sample_ok));
            } else {
                NSError *cerr = cmd.error;
                printf("[texsample] command buffer status=%ld error=%s\n", (long)cmd.status,
                       cerr != nil ? [[cerr localizedDescription] UTF8String] : "(none)");
            }
        } else {
            printf("[texsample] setup failed (pso=%s)\n", yes_no(pso != nil));
        }

        LNV_PROBE_RELEASE(smp);
        LNV_PROBE_RELEASE(readback);
        LNV_PROBE_RELEASE(staging);
        LNV_PROBE_RELEASE(rt_tex);
        LNV_PROBE_RELEASE(src_tex);
        LNV_PROBE_RELEASE(pso);
        LNV_PROBE_RELEASE(fs);
        LNV_PROBE_RELEASE(vs);
        LNV_PROBE_RELEASE(lib);
    }

    return sample_ok;
}

static bool probe_cametallayer(id<MTLDevice> dev, id<MTLCommandQueue> queue)
{
    bool drawable_ok = false;

    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyProhibited];

        NSRect frame = NSMakeRect(0.0, 0.0, 128.0, 128.0);
        NSWindow *win = [[NSWindow alloc] initWithContentRect:frame
                                                    styleMask:NSWindowStyleMaskBorderless
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
        if (win == nil) {
            printf("[cametallayer] NSWindow creation failed\n");
            return false;
        }
        [win setReleasedWhenClosed:NO];

        CAMetalLayer *layer = [[CAMetalLayer alloc] init];
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES;
        layer.drawableSize = CGSizeMake(128.0, 128.0);

        NSView *view = [win contentView];
        if (view != nil) {
            [view setWantsLayer:YES];
            [view setLayer:layer];
        }

        id<CAMetalDrawable> drawable = [layer nextDrawable];
        if (drawable == nil) {
            printf("[cametallayer] nextDrawable returned nil (window=%s view=%s)\n",
                   yes_no(win != nil), yes_no(view != nil));
        } else {
            id<MTLTexture> tex = drawable.texture;
            printf("[cametallayer] nextDrawable ok: texture=%lux%lu\n",
                   (unsigned long)(tex != nil ? tex.width : 0u),
                   (unsigned long)(tex != nil ? tex.height : 0u));
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = tex;
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.2, 0.3, 1.0);
            id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rpd];
            [enc endEncoding];
            [cmd presentDrawable:drawable];
            [cmd commit];
            [cmd waitUntilCompleted];
            drawable_ok = (cmd.status == MTLCommandBufferStatusCompleted);
            printf("[cametallayer] present+commit status=%ld ok=%s\n",
                   (long)cmd.status, yes_no(drawable_ok));
        }

        if (view != nil) {
            [view setLayer:nil];
        }
        [win close];
        LNV_PROBE_RELEASE(layer);
        LNV_PROBE_RELEASE(win);
    }

    return drawable_ok;
}

static bool probe_timestamps(id<MTLDevice> dev, id<MTLCommandQueue> queue)
{
    bool stage_ts_ok = false;

    @autoreleasepool {
        if (@available(macOS 10.15, *)) {
            MTLTimestamp cpu_ts = 0, gpu_ts = 0;
            [dev sampleTimestamps:&cpu_ts gpuTimestamp:&gpu_ts];
            printf("[timing] sampleTimestamps: cpu=%llu gpu=%llu\n",
                   (unsigned long long)cpu_ts, (unsigned long long)gpu_ts);
        }

        if (@available(macOS 11.0, *)) {
            bool at_stage = [dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary];
            bool at_draw = [dev supportsCounterSampling:MTLCounterSamplingPointAtDrawBoundary];
            bool at_blit = [dev supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary];
            bool at_dispatch = [dev supportsCounterSampling:MTLCounterSamplingPointAtDispatchBoundary];
            printf("[timing] supportsCounterSampling: stage=%s draw=%s blit=%s dispatch=%s\n",
                   yes_no(at_stage), yes_no(at_draw), yes_no(at_blit), yes_no(at_dispatch));

            NSArray<id<MTLCounterSet>> *sets = [dev counterSets];
            id<MTLCounterSet> ts_set = nil;
            printf("[timing] counterSets count=%lu\n", (unsigned long)(sets != nil ? sets.count : 0u));
            for (id<MTLCounterSet> s in sets) {
                printf("[timing]   counterSet: %s (counters=%lu)\n",
                       s.name != nil ? [s.name UTF8String] : "(null)",
                       (unsigned long)(s.counters != nil ? s.counters.count : 0u));
                if ([s.name isEqualToString:MTLCommonCounterSetTimestamp]) {
                    ts_set = s;
                }
            }

            if (at_stage && ts_set != nil) {
                MTLCounterSampleBufferDescriptor *desc = [[MTLCounterSampleBufferDescriptor alloc] init];
                desc.counterSet = ts_set;
                desc.storageMode = MTLStorageModeShared;
                desc.sampleCount = 4;
                desc.label = @"lnv_probe_timestamps";
                NSError *err = nil;
                id<MTLCounterSampleBuffer> csb = [dev newCounterSampleBufferWithDescriptor:desc error:&err];
                LNV_PROBE_RELEASE(desc);

                if (csb == nil) {
                    printf("[timing] newCounterSampleBufferWithDescriptor failed: %s\n",
                           err != nil ? [[err localizedDescription] UTF8String] : "(unknown)");
                } else {
                    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                                  width:64
                                                                                                 height:64
                                                                                              mipmapped:NO];
                    td.usage = MTLTextureUsageRenderTarget;
                    td.storageMode = MTLStorageModePrivate;
                    id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
                    if (rt != nil) {
                        id<MTLCommandBuffer> cmd = [queue commandBuffer];
                        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                        rpd.colorAttachments[0].texture = rt;
                        rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                        rpd.colorAttachments[0].storeAction = MTLStoreActionDontCare;
                        rpd.sampleBufferAttachments[0].sampleBuffer = csb;
                        rpd.sampleBufferAttachments[0].startOfVertexSampleIndex = 0;
                        rpd.sampleBufferAttachments[0].endOfVertexSampleIndex = MTLCounterDontSample;
                        rpd.sampleBufferAttachments[0].startOfFragmentSampleIndex = MTLCounterDontSample;
                        rpd.sampleBufferAttachments[0].endOfFragmentSampleIndex = 1;
                        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rpd];
                        [enc endEncoding];
                        [cmd commit];
                        [cmd waitUntilCompleted];

                        if (cmd.status == MTLCommandBufferStatusCompleted) {
                            NSData *resolved = [csb resolveCounterRange:NSMakeRange(0, 2)];
                            if (resolved != nil && resolved.length >= 2u * sizeof(uint64_t)) {
                                uint64_t ts[2] = {0, 0};
                                memcpy(ts, resolved.bytes, sizeof(ts));
                                bool valid = (ts[0] != MTLCounterErrorValue && ts[1] != MTLCounterErrorValue && ts[1] >= ts[0]);
                                stage_ts_ok = valid;
                                printf("[timing] resolved stage timestamps: t0=%llu t1=%llu delta=%llu valid=%s\n",
                                       (unsigned long long)ts[0], (unsigned long long)ts[1],
                                       (unsigned long long)(ts[1] >= ts[0] ? ts[1] - ts[0] : 0ull), yes_no(valid));
                            } else {
                                printf("[timing] resolveCounterRange returned nil or short data (len=%lu)\n",
                                       (unsigned long)(resolved != nil ? resolved.length : 0u));
                            }
                        } else {
                            printf("[timing] timestamp render pass status=%ld\n", (long)cmd.status);
                        }
                        LNV_PROBE_RELEASE(rt);
                    }
                    LNV_PROBE_RELEASE(csb);
                }
            }
        } else {
            printf("[timing] macOS < 11.0: counter sampling API unavailable\n");
        }
    }

    return stage_ts_ok;
}

int main(void)
{
    bool has_default = false;
    bool offscreen_ok = false;
    bool texsample_ok = false;
    bool drawable_ok = false;
    bool stage_ts_ok = false;

    @autoreleasepool {
        printf("=== Lunivect macOS Metal Probe (T2-MTL-01) ===\n");
        NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
        printf("[all] MTLCopyAllDevices count=%lu\n", (unsigned long)(all != nil ? all.count : 0u));
        if (all != nil) {
            NSUInteger i;
            for (i = 0; i < all.count; ++i) {
                char tag[32];
                snprintf(tag, sizeof(tag), "all[%lu]", (unsigned long)i);
                print_device_info(all[i], tag);
            }
            [all release];
        }

        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        print_device_info(dev, "default");
        has_default = (dev != nil);

        if (dev != nil) {
            id<MTLCommandQueue> queue = [dev newCommandQueue];
            if (queue == nil) {
                printf("[default] newCommandQueue failed\n");
            } else {
                offscreen_ok = probe_offscreen_and_msl(dev, queue);
                texsample_ok = probe_texture_sample(dev, queue);
                drawable_ok = probe_cametallayer(dev, queue);
                stage_ts_ok = probe_timestamps(dev, queue);
                LNV_PROBE_RELEASE(queue);
            }
            LNV_PROBE_RELEASE(dev);
        }

        printf("SUMMARY: default_device=%s offscreen_clear_and_msl=%s texture_sample=%s cametallayer_drawable=%s stage_boundary_timestamps=%s\n",
               yes_no(has_default), yes_no(offscreen_ok), yes_no(texsample_ok), yes_no(drawable_ok), yes_no(stage_ts_ok));
    }
    return 0;
}
