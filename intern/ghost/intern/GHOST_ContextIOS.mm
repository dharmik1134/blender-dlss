/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 *
 * Definition of GHOST_ContextIOS class.
 */

#include "GHOST_ContextIOS.hh"
#include "GHOST_BackgroundTaskIOS.hh"

#include "GHOST_Debug.hh"

#include <mutex>

#import <Metal/Metal.h>
#import <MetalKit/MTKView.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

static std::mutex shared_command_queue_mutex;

static void ghost_fatal_error_dialog(const char *msg)
{
  NSLog(@"Blender Metal initialization failed: %s", msg);
  exit(1);
}

MTLCommandQueue *GHOST_ContextIOS::s_shared_metal_command_queue = nil;
int GHOST_ContextIOS::s_shared_count = 0;

static const MTLPixelFormat METAL_FRAMEBUFFERPIXEL_FORMAT_EDR = MTLPixelFormatRGBA16Float;

GHOST_ContextIOS::GHOST_ContextIOS(const GHOST_ContextParams &context_params,
                                   UIView *uiView,
                                   MTKView *metalView)
    : GHOST_Context(context_params),
      ui_view_(uiView),
      metal_view_(metalView),
      metal_render_pipeline_(nil)
{
  /* Init swapchain */
  current_swapchain_index = 0;
  for (int i = 0; i < METAL_SWAPCHAIN_SIZE; i++) {
    m_defaultFramebufferMetalTexture[i].texture = nil;
    m_defaultFramebufferMetalTexture[i].index = i;
  }

  /* Verify and initialise View */
  if (metal_view_) {
    owns_metal_device_ = false;
    metalInit();
  }
  else {
    /* Initialize Metal device (Using system default) */
    id<MTLDevice> metalDevice = MTLCreateSystemDefaultDevice();

    /* An offscreen context has no scene-sized drawable. Its render targets are
     * allocated by Blender; only a minimal default framebuffer is needed here. */
    metal_view_ = [[MTKView alloc] initWithFrame:CGRectMake(0, 0, 1, 1)];
    metal_view_.contentScaleFactor = 1.0;
    GHOST_ASSERT(metal_view_, "iOS: Failed to initialize Metal View");
    metal_view_.device = metalDevice;
    [metalDevice release];
    ui_view_ = (UIView *)metal_view_;

    owns_metal_device_ = true;

    /* Enable HDR/EDR Support. */
    CAMetalLayer *metalLayer = (CAMetalLayer *)metal_view_.layer;
    metalLayer.wantsExtendedDynamicRangeContent = YES;
    metalLayer.pixelFormat = METAL_FRAMEBUFFERPIXEL_FORMAT_EDR;
    CGColorSpaceRef colorspace = CGColorSpaceCreateWithName(kCGColorSpaceExtendedSRGB);
    metalLayer.colorspace = colorspace;
    CGColorSpaceRelease(colorspace);

    if (metalDevice) {
      metalInit();
    }
    else {
      GHOST_PRINT("[ERROR] Failed to create Metal device for offscreen GHOST Context\n");
    }
  }

  /* Initialise swapinterval */
  mtl_swap_internal = 60;
}

GHOST_ContextIOS::~GHOST_ContextIOS()
{
  metalFree();

  if (owns_command_queue_) {
    std::scoped_lock lock(shared_command_queue_mutex);
    [s_shared_metal_command_queue release];
    if (--s_shared_count == 0) {
      s_shared_metal_command_queue = nil;
    }
  }

  if (owns_metal_device_) {
    if (metal_view_) {
      [metal_view_ release];
      metal_view_ = nil;
    }
  }
}

GHOST_TSuccess GHOST_ContextIOS::swapBufferRelease()
{
  return metalSwapBuffers();
}

bool GHOST_ContextIOS::beginFrame()
{
  if (frame_active_) {
    return false;
  }
  frame_active_ = true;
  frame_presented_ = false;
  return true;
}

void GHOST_ContextIOS::endFrame()
{
  frame_active_ = false;
}

GHOST_TSuccess GHOST_ContextIOS::setSwapInterval(int interval)
{
  mtl_swap_internal = interval;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_ContextIOS::getSwapInterval(int &intervalOut)
{

  intervalOut = mtl_swap_internal;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_ContextIOS::activateDrawingContext()
{
  active_context_ = this;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_ContextIOS::releaseDrawingContext()
{
  active_context_ = nullptr;
  return GHOST_kSuccess;
}

unsigned int GHOST_ContextIOS::getDefaultFramebuffer()
{
  return 0;
}

GHOST_TSuccess GHOST_ContextIOS::updateDrawingContext()
{

  if (metal_view_) {
    metalUpdateFramebuffer();
    return GHOST_kSuccess;
  }
  return GHOST_kFailure;
}

id<MTLTexture> GHOST_ContextIOS::metalOverlayTexture()
{
  /* Increment Swapchain - Only needed if context is requesting a new texture */
  current_swapchain_index = (current_swapchain_index + 1) % METAL_SWAPCHAIN_SIZE;

  /* Ensure backing texture is ready for current swapchain index */
  updateDrawingContext();

  /* Return texture */
  return m_defaultFramebufferMetalTexture[current_swapchain_index].texture;
}

MTLCommandQueue *GHOST_ContextIOS::metalCommandQueue()
{
  return s_shared_metal_command_queue;
}

id<MTLDevice> extern_device = nil;
MTLDevice *GHOST_ContextIOS::metalDevice()
{
  id<MTLDevice> device = metal_view_.device;
  extern_device = metal_view_.device;
  return (MTLDevice *)device;
}

GHOST_TSuccess GHOST_ContextIOS::initializeDrawingContext()
{
  if (!metal_view_.device || !metal_render_pipeline_ || !owns_command_queue_) {
    return GHOST_kFailure;
  }
  @autoreleasepool {
    if (metal_view_) {
      metalInitFramebuffer();
    }
  }
  activateDrawingContext();
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_ContextIOS::releaseNativeHandles()
{
  metal_view_ = nil;

  return GHOST_kSuccess;
}

void GHOST_ContextIOS::metalInit()
{
  /* clang-format off */
  @autoreleasepool {
    /* clang-format on */
    id<MTLDevice> device = metal_view_.device;

    /* Create a command queue for blit/present operation.
     * NOTE: All context should share a single command queue
     * to ensure correct ordering of work submitted from multiple contexts. */
    {
      std::scoped_lock lock(shared_command_queue_mutex);
      if (s_shared_metal_command_queue == nil) {
        s_shared_metal_command_queue = (MTLCommandQueue *)[device
            newCommandQueueWithMaxCommandBufferCount:GHOST_ContextIOS::max_command_buffer_count];
      }
      else {
        [s_shared_metal_command_queue retain];
      }
      if (!s_shared_metal_command_queue) {
        ghost_fatal_error_dialog("Failed to create the shared Metal command queue.");
      }
      s_shared_count++;
      owns_command_queue_ = true;
    }

    // Create shaders for blit operation
    NSString *source = @R"msl(
      using namespace metal;

      struct Vertex {
        float4 position [[position]];
        float2 texCoord [[attribute(0)]];
      };

      vertex Vertex vertex_shader(uint v_id [[vertex_id]]) {
        Vertex vtx;

        vtx.position.x = float(v_id & 1) * 4.0 - 1.0;
        vtx.position.y = float(v_id >> 1) * 4.0 - 1.0;
        vtx.position.z = 0.0;
        vtx.position.w = 1.0;

        vtx.texCoord = vtx.position.xy * 0.5 + 0.5;

        return vtx;
      }

      constexpr sampler s {};


      fragment float4 fragment_shader(Vertex v [[stage_in]],
                    texture2d<float> t [[texture(0)]]) {

        float4 out_tex = t.sample(s, v.texCoord);
        out_tex.a = 1.0;
        return out_tex;
      }
    )msl";

    MTLCompileOptions *options = [[[MTLCompileOptions alloc] init] autorelease];
    options.languageVersion = MTLLanguageVersion1_1;

    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:source options:options error:&error];
    if (!library) {
      NSLog(@"Metal shader compilation: %@", error);
      ghost_fatal_error_dialog(
          "GHOST_ContextIOS::metalInit: newLibraryWithSource:options:error: failed!");
    }

    // Create a render pipeline for blit operation
    MTLRenderPipelineDescriptor *desc = [[[MTLRenderPipelineDescriptor alloc] init] autorelease];

    desc.label = @"Blit";
    desc.fragmentFunction = [[library newFunctionWithName:@"fragment_shader"] autorelease];
    desc.vertexFunction = [[library newFunctionWithName:@"vertex_shader"] autorelease];
    [library autorelease];

    [desc.colorAttachments objectAtIndexedSubscript:0].pixelFormat =
        METAL_FRAMEBUFFERPIXEL_FORMAT_EDR;

    metal_render_pipeline_ = (MTLRenderPipelineState *)[device
        newRenderPipelineStateWithDescriptor:desc
                                       error:&error];
    if (!metal_render_pipeline_) {
      NSLog(@"Metal presentation pipeline: %@", error);
      ghost_fatal_error_dialog(
          "GHOST_ContextIOS::metalInit: newRenderPipelineStateWithDescriptor:error: failed!");
    }
  }
}

void GHOST_ContextIOS::metalFree()
{
  if (metal_render_pipeline_) {
    [metal_render_pipeline_ release];
    metal_render_pipeline_ = nil;
  }

  for (int i = 0; i < METAL_SWAPCHAIN_SIZE; i++) {
    if (m_defaultFramebufferMetalTexture[i].texture) {
      [m_defaultFramebufferMetalTexture[i].texture release];
      m_defaultFramebufferMetalTexture[i].texture = nil;
    }
  }
}

void GHOST_ContextIOS::metalInitFramebuffer()
{
  updateDrawingContext();
}

void GHOST_ContextIOS::metalUpdateFramebuffer()
{
  if (!GHOST_BackgroundTaskIOS::get().canSubmitGPU()) {
    return;
  }
  const CGSize size = metal_view_.drawableSize;
  if (size.width <= 0 || size.height <= 0) {
    /* A minimized or transitioning view can temporarily have no drawable. */
    return;
  }
  const size_t width = lround(size.width);
  const size_t height = lround(size.height);

  /* METAL-only path -- Test metal overlay. */
  if (m_defaultFramebufferMetalTexture[current_swapchain_index].texture &&
      m_defaultFramebufferMetalTexture[current_swapchain_index].texture.width == width &&
      m_defaultFramebufferMetalTexture[current_swapchain_index].texture.height == height)
  {
    return;
  }

  /* Free old texture */
  [m_defaultFramebufferMetalTexture[current_swapchain_index].texture release];

  id<MTLDevice> device = metal_view_.device;
  MTLTextureDescriptor *overlayDesc = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:METAL_FRAMEBUFFERPIXEL_FORMAT_EDR
                                   width:width
                                  height:height
                               mipmapped:NO];
  overlayDesc.storageMode = MTLStorageModePrivate;
  overlayDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;

  id<MTLTexture> overlayTex = [device newTextureWithDescriptor:overlayDesc];
  if (!overlayTex) {
    ghost_fatal_error_dialog(
        "GHOST_ContextIOS::metalUpdateFramebuffer: failed to create Metal overlay texture!");
  }
  else {
    overlayTex.label = [NSString stringWithFormat:@"Metal Overlay for GHOST Context %p", this];
  }

  m_defaultFramebufferMetalTexture[current_swapchain_index].texture = overlayTex;

  /* Clear texture on create */
  id<MTLCommandBuffer> cmdBuffer = [s_shared_metal_command_queue commandBuffer];
  MTLRenderPassDescriptor *passDescriptor = [MTLRenderPassDescriptor renderPassDescriptor];
  {
    auto attachment = [passDescriptor.colorAttachments objectAtIndexedSubscript:0];
    attachment.texture = m_defaultFramebufferMetalTexture[current_swapchain_index].texture;
    attachment.loadAction = MTLLoadActionClear;
    attachment.clearColor = MTLClearColorMake(0.294, 0.294, 0.294, 1.000);
    attachment.storeAction = MTLStoreActionStore;
  }
  {
    id<MTLRenderCommandEncoder> enc = [cmdBuffer
        renderCommandEncoderWithDescriptor:passDescriptor];
    [enc endEncoding];
  }
  [cmdBuffer commit];
}

void GHOST_ContextIOS::metalRegisterPresentCallback(void (*callback)(
    MTLRenderPassDescriptor *, id<MTLRenderPipelineState>, id<MTLTexture>, id<CAMetalDrawable>))
{
  this->contextPresentCallback = callback;
}

GHOST_TSuccess GHOST_ContextIOS::metalSwapBuffers()
{
  /* MTKView advances its drawable only after drawInMTKView returns. Drawable objects can be
   * reused in later frames, so pointer identity cannot identify an already presented frame. */
  if (!frame_active_ || frame_presented_ || !metal_view_ || !contextPresentCallback) {
    return GHOST_kFailure;
  }
  /* clang-format off */
  @autoreleasepool {
    /* clang-format on */
    updateDrawingContext();
    if (!m_defaultFramebufferMetalTexture[current_swapchain_index].texture) {
      return GHOST_kFailure;
    }

    /* Get a renderpass descriptor for the current view. */
    MTLRenderPassDescriptor *passDescriptor = metal_view_.currentRenderPassDescriptor;
    if (passDescriptor == nil) {
      return GHOST_kFailure;
    }
    else {
      auto attachment = [passDescriptor.colorAttachments objectAtIndexedSubscript:0];
      attachment.loadAction = MTLLoadActionClear;
      attachment.clearColor = MTLClearColorMake(0.294, 0.294, 0.294, 1.000);
      attachment.storeAction = MTLStoreActionStore;
    }

    /* Get the next drawable. */
    id<CAMetalDrawable> current_drawable = metal_view_.currentDrawable;
    if (!current_drawable) {
      return GHOST_kFailure;
    }

    frame_presented_ = true;
    (*contextPresentCallback)(passDescriptor,
                              (id<MTLRenderPipelineState>)metal_render_pipeline_,
                              m_defaultFramebufferMetalTexture[current_swapchain_index].texture,
                              current_drawable);
    return GHOST_kSuccess;
  }
}
