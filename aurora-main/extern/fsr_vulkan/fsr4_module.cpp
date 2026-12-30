// AMD FSR 4 upscaling (fsr4up-vk, which runs the shaders of AMD's Vulkan DLL natively) behind upscaler_module.h.
#include "upscaler_module.h"

#define __declspec(x) // AMD's header marks its functions for a Windows DLL
#include <ffx/api/include/ffx_api.h>
#include <ffx/api/include/vk/ffx_api_vk.h>
#include <ffx/upscalers/include/ffx_upscale.h>

#include <cstdio>
#include <memory>
#include <string>

#define SIN_EXPORT extern "C" __attribute__((visibility("default")))

struct SinUpscaler {
  SinUpscalerCreateInfo info{};
  ffxContext context = nullptr;

  bool init() {
    const auto getDeviceProcAddr =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(info.getInstanceProcAddr(info.instance, "vkGetDeviceProcAddr"));
    ffxCreateContextDescUpscaleVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    version.version = FFX_UPSCALER_VERSION;
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.header.pNext = &version.header;
    backend.deviceContext = {info.device, info.physicalDevice, getDeviceProcAddr};
    ffxCreateContextDescUpscale desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.header.pNext = &backend.header;
    desc.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
    desc.maxRenderSize = {info.renderWidth, info.renderHeight};
    desc.maxUpscaleSize = {info.outputWidth, info.outputHeight};
    const auto result = ffxCreateContext(&context, &desc.header, nullptr);
    if (result != FFX_API_RETURN_OK && info.log) {
      char text[64];
      std::snprintf(text, sizeof text, "FSR 4: create returned %u", static_cast<unsigned>(result));
      info.log(1, text);
    }
    return result == FFX_API_RETURN_OK;
  }

  FfxApiResource resource(VkImage image, VkFormat format, bool output) const {
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = format;
    create.extent = {output ? info.outputWidth : info.renderWidth, output ? info.outputHeight : info.renderHeight, 1};
    create.mipLevels = create.arrayLayers = 1;
    create.usage = output ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    return ffxApiGetResourceVK(reinterpret_cast<void*>(image), ffxApiGetImageResourceDescriptionVK(image, create, 0),
                               output ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ);
  }

  bool dispatch(const SinUpscalerFrame& frame) {
    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = frame.commandBuffer;
    d.color = resource(frame.color, VK_FORMAT_R8G8B8A8_UNORM, false);
    d.depth = resource(frame.depth, VK_FORMAT_R32_SFLOAT, false);
    d.motionVectors = resource(frame.motion, VK_FORMAT_R16G16_SFLOAT, false);
    d.output = resource(frame.output, VK_FORMAT_R8G8B8A8_UNORM, true);
    d.jitterOffset = {frame.jitterX, frame.jitterY};
    d.motionVectorScale = {1.f, 1.f};
    d.renderSize = {info.renderWidth, info.renderHeight};
    d.upscaleSize = {info.outputWidth, info.outputHeight};
    d.frameTimeDelta = frame.frameTimeMs;
    d.preExposure = 1.f;
    d.reset = frame.reset != VK_FALSE;
    // The draw stream has no camera; the same stand-in values as the Direct3D 12 path.
    d.cameraNear = 0.1f;
    d.cameraFar = 1000.f;
    d.cameraFovAngleVertical = 1.f;
    d.viewSpaceToMetersFactor = 1.f;
    d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    return ffxDispatch(&context, &d.header) == FFX_API_RETURN_OK;
  }

  ~SinUpscaler() {
    if (context) ffxDestroyContext(&context, nullptr);
  }
};

SIN_EXPORT const char* sinUpscalerName() {
  static const std::string name = "FSR " + std::to_string(FFX_UPSCALER_VERSION_MAJOR) + "." +
                                  std::to_string(FFX_UPSCALER_VERSION_MINOR) + "." +
                                  std::to_string(FFX_UPSCALER_VERSION_PATCH);
  return name.c_str();
}

SIN_EXPORT SinUpscaler* sinUpscalerCreate(const SinUpscalerCreateInfo* info) {
  auto upscaler = std::make_unique<SinUpscaler>();
  upscaler->info = *info;
  return upscaler->init() ? upscaler.release() : nullptr;
}

SIN_EXPORT int sinUpscalerDispatch(SinUpscaler* upscaler, const SinUpscalerFrame* frame) { return upscaler->dispatch(*frame); }

SIN_EXPORT void sinUpscalerDestroy(SinUpscaler* upscaler) { delete upscaler; }
