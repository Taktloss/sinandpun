// AMD FSR 3.1 upscaling (FidelityFX SDK v1.1.4, Vulkan backend) behind the interface of upscaler_module.h.
#include "upscaler_module.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <ffx_host_vk.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>

#define SIN_EXPORT extern "C" __attribute__((visibility("default")))

namespace {
SinUpscalerLog g_log = nullptr;

void log(int level, const char* message) {
  if (g_log) g_log(level, message);
}

struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
};

VkImageCreateInfo image_info(VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  return info;
}
} // namespace

struct SinUpscaler {
  SinUpscalerCreateInfo info{};
  FfxHostVkFunctions host;
  PFN_vkCreateImage createImage = nullptr;
  PFN_vkDestroyImage destroyImage = nullptr;
  PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = nullptr;
  PFN_vkAllocateMemory allocateMemory = nullptr;
  PFN_vkFreeMemory freeMemory = nullptr;
  PFN_vkBindImageMemory bindImageMemory = nullptr;
  PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
  std::unique_ptr<void, decltype(&std::free)> scratch{nullptr, &std::free};
  VkDeviceContext deviceContext{};
  FfxFsr3UpscalerContext context{};
  bool haveContext = false;
  // Written and read inside one dispatch; the component interface wants them from the caller.
  Image dilatedDepth, dilatedMotion, previousDepth;
  bool imagesReady = false;

  bool make_image(Image& image, VkFormat format) {
    image.info = image_info(format, info.renderWidth, info.renderHeight,
                            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (createImage(info.device, &image.info, nullptr, &image.image) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    getImageMemoryRequirements(info.device, image.image, &need);
    VkPhysicalDeviceMemoryProperties memory{};
    host.GetPhysicalDeviceMemoryProperties(info.physicalDevice, &memory);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = need.size;
    allocate.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < memory.memoryTypeCount && allocate.memoryTypeIndex == UINT32_MAX; ++i) {
      if ((need.memoryTypeBits >> i & 1) && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        allocate.memoryTypeIndex = i;
    }
    return allocate.memoryTypeIndex != UINT32_MAX &&
           allocateMemory(info.device, &allocate, nullptr, &image.memory) == VK_SUCCESS &&
           bindImageMemory(info.device, image.image, image.memory, 0) == VK_SUCCESS;
  }

  bool init() {
    const auto instanceProc = [&](auto& fn, const char* name) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(info.getInstanceProcAddr(info.instance, name));
      return fn != nullptr;
    };
    if (!instanceProc(host.GetPhysicalDeviceProperties, "vkGetPhysicalDeviceProperties") ||
        !instanceProc(host.GetPhysicalDeviceProperties2, "vkGetPhysicalDeviceProperties2") ||
        !instanceProc(host.GetPhysicalDeviceFeatures, "vkGetPhysicalDeviceFeatures") ||
        !instanceProc(host.GetPhysicalDeviceFeatures2, "vkGetPhysicalDeviceFeatures2") ||
        !instanceProc(host.GetPhysicalDeviceMemoryProperties, "vkGetPhysicalDeviceMemoryProperties") ||
        !instanceProc(host.EnumerateDeviceExtensionProperties, "vkEnumerateDeviceExtensionProperties") ||
        !instanceProc(host.GetDeviceProcAddr, "vkGetDeviceProcAddr"))
      return false;
    const auto deviceProc = [&](auto& fn, const char* name) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(host.GetDeviceProcAddr(info.device, name));
      return fn != nullptr;
    };
    if (!deviceProc(host.CreateBuffer, "vkCreateBuffer") || !deviceProc(createImage, "vkCreateImage") ||
        !deviceProc(destroyImage, "vkDestroyImage") ||
        !deviceProc(getImageMemoryRequirements, "vkGetImageMemoryRequirements") ||
        !deviceProc(allocateMemory, "vkAllocateMemory") || !deviceProc(freeMemory, "vkFreeMemory") ||
        !deviceProc(bindImageMemory, "vkBindImageMemory") || !deviceProc(cmdPipelineBarrier, "vkCmdPipelineBarrier"))
      return false;
    // The backend looks at what the GPU supports; tell it what is enabled on this device instead. Wave64 stays hidden: it
    // blurs the picture on RADV (PORTING.md of xplane-fsr3).
    FfxHostVkEnabled enabled;
    if (info.shaderFloat16) {
      enabled.deviceExtensions.push_back(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
      enabled.shaderFloat16 = enabled.shaderInt16 = true;
    }
    ffxHostVkSet(host, enabled);

    const size_t scratchSize = (ffxGetScratchMemorySizeVK(info.physicalDevice, FFX_FSR3UPSCALER_CONTEXT_COUNT) + 63) / 64 * 64;
    scratch.reset(std::aligned_alloc(64, scratchSize));
    if (!scratch) return false;
    std::memset(scratch.get(), 0, scratchSize); // ffxGetInterfaceVK reads a reference count from it
    deviceContext = {info.device, info.physicalDevice, host.GetDeviceProcAddr};
    FfxFsr3UpscalerContextDescription description{};
    if (ffxGetInterfaceVK(&description.backendInterface, ffxGetDeviceVK(&deviceContext), scratch.get(), scratchSize,
                          FFX_FSR3UPSCALER_CONTEXT_COUNT) != FFX_OK)
      return false;
    description.maxRenderSize = {info.renderWidth, info.renderHeight};
    description.maxUpscaleSize = {info.outputWidth, info.outputHeight};
    description.fpMessage = [](FfxMsgType type, const wchar_t* message) {
      char text[256];
      std::snprintf(text, sizeof text, "FSR 3: %ls", message);
      log(type == FFX_MESSAGE_TYPE_ERROR ? 2 : 1, text);
    };
    if (ffxFsr3UpscalerContextCreate(&context, &description) != FFX_OK) return false;
    haveContext = true;
    return make_image(dilatedDepth, VK_FORMAT_R32_SFLOAT) && make_image(dilatedMotion, VK_FORMAT_R16G16_SFLOAT) &&
           make_image(previousDepth, VK_FORMAT_R32_UINT);
  }

  bool dispatch(const SinUpscalerFrame& frame) {
    if (!imagesReady) {
      VkImageMemoryBarrier barriers[3];
      const Image* images[] = {&dilatedDepth, &dilatedMotion, &previousDepth};
      for (int i = 0; i < 3; ++i) {
        barriers[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barriers[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[i].srcQueueFamilyIndex = barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[i].image = images[i]->image;
        barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      }
      cmdPipelineBarrier(frame.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                         nullptr, 0, nullptr, 3, barriers);
      imagesReady = true;
    }
    const auto input = [&](VkImage image, VkFormat format, const wchar_t* name) {
      const auto create = image_info(format, info.renderWidth, info.renderHeight, VK_IMAGE_USAGE_SAMPLED_BIT);
      return ffxGetResourceVK(reinterpret_cast<void*>(image), ffxGetImageResourceDescriptionVK(image, create), name,
                              FFX_RESOURCE_STATE_COMPUTE_READ);
    };
    const auto internal = [&](const Image& image, const wchar_t* name) {
      return ffxGetResourceVK(reinterpret_cast<void*>(image.image),
                              ffxGetImageResourceDescriptionVK(image.image, image.info, FFX_RESOURCE_USAGE_UAV), name,
                              FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    };
    FfxFsr3UpscalerDispatchDescription d{};
    d.commandList = ffxGetCommandListVK(frame.commandBuffer);
    d.color = input(frame.color, VK_FORMAT_R8G8B8A8_UNORM, L"color");
    d.depth = input(frame.depth, VK_FORMAT_R32_SFLOAT, L"depth");
    d.motionVectors = input(frame.motion, VK_FORMAT_R16G16_SFLOAT, L"motion");
    const auto output = image_info(VK_FORMAT_R8G8B8A8_UNORM, info.outputWidth, info.outputHeight, VK_IMAGE_USAGE_STORAGE_BIT);
    d.output = ffxGetResourceVK(reinterpret_cast<void*>(frame.output),
                                ffxGetImageResourceDescriptionVK(frame.output, output, FFX_RESOURCE_USAGE_UAV), L"output",
                                FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    d.dilatedDepth = internal(dilatedDepth, L"dilatedDepth");
    d.dilatedMotionVectors = internal(dilatedMotion, L"dilatedMotionVectors");
    d.reconstructedPrevNearestDepth = internal(previousDepth, L"reconstructedPrevNearestDepth");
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
    return ffxFsr3UpscalerContextDispatch(&context, &d) == FFX_OK;
  }

  ~SinUpscaler() {
    if (haveContext) ffxFsr3UpscalerContextDestroy(&context);
    for (Image* image : {&dilatedDepth, &dilatedMotion, &previousDepth}) {
      if (image->image) destroyImage(info.device, image->image, nullptr);
      if (image->memory) freeMemory(info.device, image->memory, nullptr);
    }
  }
};

SIN_EXPORT const char* sinUpscalerName() {
  static const std::string name = "FSR " + std::to_string(FFX_FSR3UPSCALER_VERSION_MAJOR) + "." +
                                  std::to_string(FFX_FSR3UPSCALER_VERSION_MINOR) + "." +
                                  std::to_string(FFX_FSR3UPSCALER_VERSION_PATCH);
  return name.c_str();
}

SIN_EXPORT SinUpscaler* sinUpscalerCreate(const SinUpscalerCreateInfo* info) {
  g_log = info->log;
  auto upscaler = std::make_unique<SinUpscaler>();
  upscaler->info = *info;
  return upscaler->init() ? upscaler.release() : nullptr;
}

SIN_EXPORT int sinUpscalerDispatch(SinUpscaler* upscaler, const SinUpscalerFrame* frame) { return upscaler->dispatch(*frame); }

SIN_EXPORT void sinUpscalerDestroy(SinUpscaler* upscaler) { delete upscaler; }
