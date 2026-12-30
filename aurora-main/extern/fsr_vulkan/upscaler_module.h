#pragma once

#include <vulkan/vulkan.h>

#include <stdint.h>

// Interface between lib/webgpu/fsr_vulkan.cpp and the temporal upscalers it loads at run time (libsin_fsr3.so).
// A module only records into the command buffer it is given: the caller owns the device, the images, their
// synchronisation and the submit. All calls come from one thread.
extern "C" {

typedef void (*SinUpscalerLog)(int level, const char* message); // 0 = info, 1 = warning, 2 = error

typedef struct {
  VkInstance instance;
  VkPhysicalDevice physicalDevice;
  VkDevice device;
  PFN_vkGetInstanceProcAddr getInstanceProcAddr;
  VkBool32 shaderFloat16; // shaderFloat16 and shaderInt16 are both enabled on `device`
  uint32_t renderWidth, renderHeight;
  uint32_t outputWidth, outputHeight;
  SinUpscalerLog log;
} SinUpscalerCreateInfo;

typedef struct {
  VkCommandBuffer commandBuffer;
  // In SHADER_READ_ONLY_OPTIMAL before and after the call: RGBA8 colour, R32F depth (0 = near), RG16F motion in render
  // pixels (previous minus current position).
  VkImage color, depth, motion;
  VkImage output; // RGBA8, in GENERAL before and after the call
  float jitterX, jitterY; // the picture was shifted by this many render pixels, right and down
  float frameTimeMs;
  VkBool32 reset; // drop the history
} SinUpscalerFrame;

typedef struct SinUpscaler SinUpscaler;

// Exported by every module. create returns null and dispatch returns 0 on failure.
typedef const char* (*PFN_sinUpscalerName)(void); // "FSR 3.1.5"
typedef SinUpscaler* (*PFN_sinUpscalerCreate)(const SinUpscalerCreateInfo* info);
typedef int (*PFN_sinUpscalerDispatch)(SinUpscaler* upscaler, const SinUpscalerFrame* frame);
typedef void (*PFN_sinUpscalerDestroy)(SinUpscaler* upscaler); // the device must be idle

}
